import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaRuntime

@testable import GhostMediaReceiver

final class SilentOutput: PlayoutSink {
    let route: AudioOutputRoute? = nil
    let bufferedFrames = 0
    let underflowEvents: UInt64 = 0
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult { .staleRoute }
    func beginPlayout(epoch: UInt64) -> Bool { false }
}

final class ClientIdentity: @unchecked Sendable {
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
final class TLSClient {
    private var socket: OpaquePointer?
    private var tls: OpaquePointer?
    private var decoder = ControlFrameDecoder()

    init(port: UInt16, identity: ClientIdentity, server: Data) throws {
        try requireRuntime(gm_runtime_tcp_connect("127.0.0.1", port, 5_000, &socket), "connect")
        var expected = [UInt8](server)
        try requireRuntime(expected.withUnsafeMutableBufferPointer {
            gm_runtime_tls_client_create_any(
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
    func hello(udpPort: UInt16 = 49_152) throws {
        try request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":\#(udpPort)}"#)
    }
    func ping(id: Int) throws { try request(#"{"v":1,"id":\#(id),"type":"ping","token":"abc"}"#) }
    func reply() throws -> ControlMessageKind {
        try ProtocolCore.parseControlMessage(nextMessage()).kind
    }
    /// The next message's fields, after checking it with the shared parser.
    func json() throws -> [String: Any] {
        let message = try nextMessage()
        _ = try ProtocolCore.parseControlMessage(message)
        return try JSONSerialization.jsonObject(with: message) as! [String: Any]
    }
    /// The secret that the media keys come from.
    func exporter(context: Data) throws -> Data {
        var context = [UInt8](context), output = [UInt8](repeating: 0, count: 64)
        try requireRuntime(context.withUnsafeMutableBufferPointer { context in
            output.withUnsafeMutableBufferPointer {
                gm_runtime_tls_export(
                    tls, gm_bytes(data: context.baseAddress, size: context.count),
                    gm_mut_bytes(data: $0.baseAddress, size: $0.count))
            }
        }, "export")
        return Data(output)
    }
    /// Raw bytes from a video connection.
    func read(_ size: Int) throws -> [UInt8] {
        var bytes = [UInt8](repeating: 0, count: size)
        try requireRuntime(bytes.withUnsafeMutableBufferPointer {
            gm_runtime_tls_receive_exact(tls, gm_mut_bytes(data: $0.baseAddress, size: size))
        }, "read")
        return bytes
    }
    private func nextMessage() throws -> Data {
        var bytes = [UInt8](repeating: 0, count: 4_096)
        while true {
            if let payload = try decoder.nextPayload() { return payload }
            var count = 0
            try requireRuntime(bytes.withUnsafeMutableBufferPointer {
                gm_runtime_tls_receive(tls, gm_mut_bytes(data: $0.baseAddress, size: $0.count), &count)
            }, "receive")
            decoder.append(Data(bytes.prefix(count)))
        }
    }
}
