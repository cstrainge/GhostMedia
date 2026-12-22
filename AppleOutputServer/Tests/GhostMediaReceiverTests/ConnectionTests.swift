import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaRuntime
import Testing

@testable import GhostMediaReceiver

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
        sink: SilentOutput(), microphone: nil, camera: nil,
        onEvent: { if case .connected = $0 { log.add("session") } },
        onVideo: { log.add("video " + String(decoding: $0.received, as: UTF8.self)) }
    )
    let port = try server.tcpPort()
    Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
    defer { server.cancel() }
    func connect(_ key: ClientIdentity) throws -> TLSClient {
        try TLSClient(port: port, identity: key, server: identity.spkiDigest)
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
