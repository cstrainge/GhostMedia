import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import GhostMediaRuntime

/// A connection to or from a paired computer, after the pinned TLS handshake. Use it from
/// one thread at a time.
final class SecureConnection: @unchecked Sendable {
    let host: String
    /// The key that the other computer proved to have.
    let peerSPKIDigest: Data
    /// Bytes already read from the other computer.
    fileprivate(set) var received = Data()

    private let socket: TCPSocket
    private var session: AppleRuntimeTLSSession?
    var tls: AppleRuntimeTLSSession { session! }

    fileprivate init(socket: TCPSocket, identity: AppleOutputIdentity, allowedSPKIDigests: [Data]) throws {
        self.socket = socket
        host = try socket.peerHost()
        let session = try AppleRuntimeTLSSession.accept(
            connection: socket.pointer, identity: identity,
            allowedSPKIDigests: allowedSPKIDigests
        )
        try session.handshake()
        peerSPKIDigest = try session.peerSPKIDigest()
        self.session = session
    }

    /// Opens a connection. Blocks for at most the timeout for each step, and fails if the
    /// computer there holds none of the keys.
    init(
        connectingTo host: String, port: UInt16, identity: AppleOutputIdentity,
        allowedSPKIDigests: [Data], timeoutMilliseconds: UInt32
    ) throws {
        let socket = try TCPSocket.connect(
            host: host, port: port, timeoutMilliseconds: timeoutMilliseconds
        )
        self.socket = socket
        self.host = host
        let session = try AppleRuntimeTLSSession.connect(
            connection: socket.pointer, identity: identity,
            allowedSPKIDigests: allowedSPKIDigests
        )
        try session.handshake()
        peerSPKIDigest = try session.peerSPKIDigest()
        self.session = session
    }

    /// The TLS session borrows the socket, so it must go first.
    deinit { session = nil }

    /// Returns the client's next bytes, including any that already arrived.
    func read(count: Int) throws -> Data {
        while received.count < count { try receive() }
        defer { received = Data(received.dropFirst(count)) }
        return Data(received.prefix(count))
    }

    /// Lets the socket hold about 100 ms of video.
    func setLowLatency() throws {
        try requireRuntime(gm_runtime_tcp_set_low_latency(socket.pointer, 65_536), "low latency")
    }

    /// Bytes that already arrived, or nil if there are too few.
    func take(count: Int) -> Data? {
        guard received.count >= count else { return nil }
        defer { received = Data(received.dropFirst(count)) }
        return Data(received.prefix(count))
    }

    /// Reads what arrives, if anything does in time.
    func receive(waitingUpTo milliseconds: UInt32) throws {
        var bytes = [UInt8](repeating: 0, count: 4_096)
        let count = try tls.receive(into: &bytes, waitingUpTo: milliseconds)
        received.append(contentsOf: bytes.prefix(count))
    }

    fileprivate func receive() throws {
        var bytes = [UInt8](repeating: 0, count: 4_096)
        let count = try tls.receive(into: &bytes)
        received.append(contentsOf: bytes.prefix(count))
    }
}

/// Accepts connections on its own threads, so that more can arrive during a session. The
/// first bytes say what a connection is for: a control session waits until the same computer
/// has no other, and a video, input or clipboard connection goes to its handler at once.
final class ConnectionAcceptor: @unchecked Sendable {
    /// Starts a video connection. A control frame starts with a length below 2^24, so its
    /// first byte is zero.
    static let videoMagic = Data("GMV1".utf8)
    static let inputMagic = Data("GMI2".utf8)
    static let clipboardMagic = Data("GMC1".utf8)
    /// How soon the port is free again after `cancel`.
    private static let acceptMilliseconds: UInt32 = 250
    /// Unauthenticated peers can hold no more than this many threads.
    private static let maximumHandshakes = 16

    private let listener: TCPSocket
    private let identity: AppleOutputIdentity
    private let allowedSPKIDigests: @Sendable () -> [Data]
    private let timeoutMilliseconds: UInt32
    private let onVideo: @Sendable (SecureConnection) -> Void
    private let onInput: @Sendable (SecureConnection) -> Void
    private let onClipboard: @Sendable (SecureConnection) -> Void
    private let condition = NSCondition()

    // Guarded by condition.
    private var isStarted = false
    private var isCancelled = false
    private var handshakes = 0
    private var waiting: [SecureConnection] = []  // At most one from each computer.
    private var serving: Set<Data> = []  // Keys of the computers that have a session.

    /// `allowedSPKIDigests` is asked for every connection, from any thread.
    /// `onVideo`, `onInput` and `onClipboard` run on a private thread and may block it. By default such a
    /// connection is closed.
    init(
        listener: TCPSocket, identity: AppleOutputIdentity,
        allowedSPKIDigests: @escaping @Sendable () -> [Data],
        timeoutMilliseconds: UInt32, onVideo: @escaping @Sendable (SecureConnection) -> Void = { _ in },
        onInput: @escaping @Sendable (SecureConnection) -> Void = { _ in },
        onClipboard: @escaping @Sendable (SecureConnection) -> Void = { _ in }
    ) {
        self.listener = listener
        self.identity = identity
        self.allowedSPKIDigests = allowedSPKIDigests
        self.timeoutMilliseconds = timeoutMilliseconds
        self.onVideo = onVideo
        self.onInput = onInput
        self.onClipboard = onClipboard
    }

    /// Waits for a computer that wants a control session and has none. Returns nil at the
    /// deadline or once cancelled. Several threads may wait. Call `finish` after the session.
    func nextSession(waitingUpTo wait: Duration) -> SecureConnection? {
        let (seconds, attoseconds) = wait.components
        let deadline = Date(timeIntervalSinceNow: Double(seconds) + Double(attoseconds) / 1e18)
        condition.lock()
        defer { condition.unlock() }
        startWhileLocked()
        while true {
            if isCancelled { return nil }
            if let index = waiting.firstIndex(where: { !serving.contains($0.peerSPKIDigest) }) {
                let connection = waiting.remove(at: index)
                serving.insert(connection.peerSPKIDigest)
                return connection
            }
            guard condition.wait(until: deadline) else { return nil }
        }
    }

    /// Lets the same computer have its next session.
    func finish(_ connection: SecureConnection) {
        condition.withLock {
            serving.remove(connection.peerSPKIDigest)
            condition.broadcast()
        }
    }

    func cancel() {
        condition.lock()
        isCancelled = true
        waiting = []
        condition.broadcast()
        condition.unlock()
    }

    private func startWhileLocked() {
        guard !isStarted, !isCancelled else { return }
        isStarted = true
        let thread = Thread { [weak self, listener, timeoutMilliseconds] in
            while true {
                let began = ContinuousClock.now
                let socket = listener.accept(
                    timeoutMilliseconds: Self.acceptMilliseconds, ioTimeoutMilliseconds: timeoutMilliseconds)
                guard let self, !condition.withLock({ self.isCancelled }) else { return }
                if let socket {
                    startHandshake(socket)
                } else if ContinuousClock.now - began < .milliseconds(100) {
                    Thread.sleep(forTimeInterval: 0.1)  // An error rather than the timeout.
                }
            }
        }
        thread.name = "GhostMedia accept"
        thread.start()
    }

    private func startHandshake(_ socket: TCPSocket) {
        let isAllowed = condition.withLock { () -> Bool in
            guard handshakes < Self.maximumHandshakes else { return false }
            handshakes += 1
            return true
        }
        guard isAllowed else { return }  // Closes the socket.
        let pending = Pending(socket)
        let thread = Thread { [weak self, identity, allowedSPKIDigests] in
            // Fails for anyone without the key of a paired computer.
            let connection = try? Self.open(
                pending.take(), identity: identity, allowedSPKIDigests: allowedSPKIDigests
            )
            self?.finishHandshake(connection)
        }
        thread.name = "GhostMedia handshake"
        thread.start()
    }

    /// Returns the connection once enough has arrived to tell what it is for.
    private static func open(
        _ socket: TCPSocket, identity: AppleOutputIdentity,
        allowedSPKIDigests: () -> [Data]
    ) throws -> SecureConnection {
        let connection = try SecureConnection(
            socket: socket, identity: identity, allowedSPKIDigests: allowedSPKIDigests()
        )
        while connection.received.count < videoMagic.count { try connection.receive() }
        // It may have been removed meanwhile.
        guard allowedSPKIDigests().contains(connection.peerSPKIDigest) else {
            throw ReceiverError.removed
        }
        return connection
    }

    private func finishHandshake(_ connection: SecureConnection?) {
        let start = connection?.received ?? Data()
        let handler: (@Sendable (SecureConnection) -> Void)? =
            if start.starts(with: Self.videoMagic) { onVideo }
            else if start.starts(with: Self.inputMagic) { onInput }
            else if start.starts(with: Self.clipboardMagic) { onClipboard }
            else { nil }
        condition.withLock {
            handshakes -= 1
            guard let connection, handler == nil, !isCancelled else { return }
            // The newest wins; an older one waiting is likely dead.
            waiting.removeAll { $0.peerSPKIDigest == connection.peerSPKIDigest }
            waiting.append(connection)
            condition.broadcast()
        }
        if let connection { handler?(connection) }
    }

    /// Hands a socket to exactly one thread.
    private final class Pending: @unchecked Sendable {
        private var socket: TCPSocket?
        init(_ socket: TCPSocket) { self.socket = socket }
        func take() -> TCPSocket {
            defer { socket = nil }
            return socket!
        }
    }
}
