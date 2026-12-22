import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaRuntime
import Testing

@testable import GhostMediaReceiver

private final class NoOutput: PlayoutSink {
    let route: AudioOutputRoute? = nil
    let bufferedFrames = 0
    let underflowEvents: UInt64 = 0
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult { .staleRoute }
    func beginPlayout(epoch: UInt64) -> Bool { false }
}

private final class ClientIdentity: @unchecked Sendable {
    let pointer: OpaquePointer
    let digest: Data
    init() throws {
        var pointer: OpaquePointer?
        try requireRuntime(gm_runtime_identity_generate(&pointer), "generate")
        let identity = pointer!
        self.pointer = identity
        var digest = [UInt8](repeating: 0, count: 32)
        try digest.withUnsafeMutableBufferPointer {
            try requireRuntime(gm_runtime_identity_spki_sha256(
                identity, gm_mut_bytes(data: $0.baseAddress, size: 32)
            ), "digest")
        }
        self.digest = Data(digest)
    }
    deinit { gm_runtime_identity_destroy(pointer) }
}

/// The Windows end of a connection, on loopback.
private final class Client {
    private var socket: OpaquePointer?
    private var tls: OpaquePointer?
    private var decoder = ControlFrameDecoder()

    init(port: UInt16, identity: ClientIdentity, server: Data) throws {
        try requireRuntime(gm_runtime_tcp_connect("127.0.0.1", port, 5_000, &socket), "connect")
        var expected = [UInt8](server)
        try requireRuntime(expected.withUnsafeMutableBufferPointer {
            gm_runtime_tls_client_create(
                socket, identity.pointer, gm_bytes(data: $0.baseAddress, size: 32), &tls
            )
        }, "TLS")
        try requireRuntime(gm_runtime_tls_handshake(tls), "handshake")
    }
    deinit {
        gm_runtime_tls_session_destroy(tls)
        gm_runtime_tcp_socket_destroy(socket)
    }
    func send(_ data: Data) throws {
        var bytes = [UInt8](data)
        try requireRuntime(bytes.withUnsafeMutableBufferPointer {
            gm_runtime_tls_send_all(tls, gm_bytes(data: $0.baseAddress, size: $0.count))
        }, "send")
    }
    func request(_ json: String) throws { try send(ProtocolCore.encodeControlFrame(json)) }
    func hello() throws {
        try request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152}"#)
    }
    func ping(id: Int) throws { try request(#"{"v":1,"id":\#(id),"type":"ping","token":"abc"}"#) }
    func reply() throws -> ControlMessageKind {
        var bytes = [UInt8](repeating: 0, count: 4_096)
        while true {
            if let payload = try decoder.nextPayload() {
                return try ProtocolCore.parseControlMessage(payload).kind
            }
            var count = 0
            try requireRuntime(bytes.withUnsafeMutableBufferPointer {
                gm_runtime_tls_receive(tls, gm_mut_bytes(data: $0.baseAddress, size: $0.count), &count)
            }, "receive")
            decoder.append(Data(bytes.prefix(count)))
        }
    }
}

private final class Log: @unchecked Sendable {
    private let lock = NSLock()
    private var values: [String] = []
    func add(_ value: String) { lock.withLock { values.append(value) } }
    func count(_ value: String) -> Int { lock.withLock { values.filter { $0 == value }.count } }
    func wait(for value: String, count wanted: Int = 1) -> Bool {
        for _ in 0..<400 where count(value) < wanted { Thread.sleep(forTimeInterval: 0.005) }
        return count(value) >= wanted
    }
}

@Test
func otherConnectionsDoNotDisturbASession() throws {
    let identity = try AppleOutputIdentity.ephemeral(), windows = try ClientIdentity()
    let log = Log()
    let server = try ReceiverServer(
        configuration: ReceiverConfiguration(
            identity: identity, clientSPKIDigest: windows.digest, tcpPort: 0, udpPort: 0
        ),
        sink: NoOutput(), microphone: nil,
        onEvent: { if case .connected = $0 { log.add("session") } },
        onVideo: { log.add("video " + String(decoding: $0.received, as: UTF8.self)) }
    )
    let port = try server.tcpPort()
    Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
    defer { server.cancel() }
    func connect(_ key: ClientIdentity) throws -> Client {
        try Client(port: port, identity: key, server: identity.spkiDigest)
    }

    let first = try connect(windows)
    try first.hello()
    #expect(try first.reply() == .responseResult)

    // A video connection arrives at once, while the session keeps answering.
    let video = try connect(windows)
    try video.send(Data("GMV1".utf8))
    #expect(log.wait(for: "video GMV1"))
    try first.ping(id: 2)
    #expect(try first.reply() == .responseResult)

    // A stranger gets nothing, and neither does one that never starts TLS.
    let stranger = try ClientIdentity()
    #expect(throws: (any Error).self) {
        let refused = try connect(stranger)
        try refused.hello()
        _ = try refused.reply()
    }
    var idle: OpaquePointer?
    try requireRuntime(gm_runtime_tcp_connect("127.0.0.1", port, 5_000, &idle), "connect")
    defer { gm_runtime_tcp_socket_destroy(idle) }
    try first.ping(id: 3)
    #expect(try first.reply() == .responseResult)

    // A second session waits for the first to end.
    let second = try connect(windows)
    try second.hello()
    Thread.sleep(forTimeInterval: 0.2)
    #expect(log.count("session") == 1)
    try first.request(#"{"v":1,"id":4,"type":"session.close"}"#)
    #expect(try first.reply() == .responseResult)
    #expect(try second.reply() == .responseResult)
    #expect(log.count("session") == 2)
}
