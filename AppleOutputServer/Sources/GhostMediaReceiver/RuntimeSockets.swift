import Foundation
import GhostMediaRuntime

public enum ReceiverError: Error, Equatable, Sendable {
    case runtime(operation: String, detail: String)
    case noConnection
    case cancelled
    /// The other computer is no longer paired with this one.
    case removed
    case timedOut
    case unexpectedRequest(String)
    case mediaWorkerFailed(String)
}

func requireRuntime(_ status: gm_status, _ operation: String) throws {
    guard status == GM_OK else {
        throw ReceiverError.runtime(
            operation: operation,
            detail: "\(String(cString: gm_status_string(status))): "
                + String(cString: gm_runtime_last_error())
        )
    }
}

private func text(_ buffer: [CChar]) -> String {
    String(decoding: buffer.prefix { $0 != 0 }.map(UInt8.init(bitPattern:)), as: UTF8.self)
}

final class TCPSocket {
    let pointer: OpaquePointer

    private init(_ pointer: OpaquePointer) { self.pointer = pointer }
    deinit { gm_runtime_tcp_socket_destroy(pointer) }

    static func listen(port: UInt16, timeoutMilliseconds: UInt32) throws -> TCPSocket {
        var pointer: OpaquePointer?
        try requireRuntime(
            gm_runtime_tcp_listen_ipv4(port, timeoutMilliseconds, &pointer), "listen"
        )
        return TCPSocket(pointer!)
    }

    /// `host` is an IPv4 address. The timeout also applies to later I/O on the connection.
    static func connect(
        host: String, port: UInt16, timeoutMilliseconds: UInt32
    ) throws -> TCPSocket {
        var pointer: OpaquePointer?
        try requireRuntime(
            gm_runtime_tcp_connect(host, port, timeoutMilliseconds, &pointer), "connect"
        )
        return TCPSocket(pointer!)
    }

    /// Returns nil on failure, which includes the wait timing out. `ioTimeoutMilliseconds`
    /// applies to later I/O on the connection.
    func accept(timeoutMilliseconds: UInt32, ioTimeoutMilliseconds: UInt32) -> TCPSocket? {
        var pointer: OpaquePointer?
        guard gm_runtime_tcp_accept(self.pointer, timeoutMilliseconds, &pointer) == GM_OK,
            let connection = pointer.map(TCPSocket.init),
            gm_runtime_tcp_set_timeout(connection.pointer, ioTimeoutMilliseconds) == GM_OK
        else { return nil }
        return connection
    }

    func localPort() throws -> UInt16 {
        var port: UInt16 = 0
        try requireRuntime(gm_runtime_tcp_local_port(pointer, &port), "local TCP port")
        return port
    }

    func peerHost() throws -> String {
        var host = [CChar](repeating: 0, count: 64)
        var port: UInt16 = 0
        try requireRuntime(
            gm_runtime_tcp_peer_ipv4(pointer, &host, host.count, &port), "peer address"
        )
        return text(host)
    }
}

final class UDPSocket {
    private let pointer: OpaquePointer
    private var buffer = [UInt8](repeating: 0, count: Int(GM_MEDIA_MAX_DATAGRAM_BYTES))
    private var host = [CChar](repeating: 0, count: 64)

    init(port: UInt16, timeoutMilliseconds: UInt32) throws {
        var pointer: OpaquePointer?
        try requireRuntime(
            gm_runtime_udp_bind_ipv4(port, timeoutMilliseconds, &pointer), "UDP bind"
        )
        self.pointer = pointer!
    }

    deinit { gm_runtime_udp_socket_destroy(pointer) }

    func localPort() throws -> UInt16 {
        var port: UInt16 = 0
        try requireRuntime(gm_runtime_udp_local_port(pointer, &port), "local UDP port")
        return port
    }

    /// Returns nil on failure, which includes the timeout.
    func receive() -> (datagram: Data, host: String, port: UInt16)? {
        var received = 0
        var port: UInt16 = 0
        let status = buffer.withUnsafeMutableBufferPointer {
            gm_runtime_udp_receive_from(
                pointer, gm_mut_bytes(data: $0.baseAddress, size: $0.count),
                &received, &host, host.count, &port
            )
        }
        guard status == GM_OK else { return nil }
        return (Data(buffer.prefix(received)), text(host), port)
    }

    /// Best effort: a lost reply is recovered by the sender's retry.
    func send(_ datagram: Data, host: String, port: UInt16) -> Bool {
        datagram.withUnsafeBytes {
            gm_runtime_udp_send_to(
                pointer, host, port,
                gm_bytes(data: $0.bindMemory(to: UInt8.self).baseAddress, size: $0.count)
            )
        } == GM_OK
    }
}
