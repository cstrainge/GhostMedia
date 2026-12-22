import Foundation

public enum OutputServerState: Equatable, Sendable {
    case stopped
    /// Nothing listens until a client is approved.
    case needsPairing
    /// Waiting for a client. `connectionLost` is true after a session ended unexpectedly.
    case listening(connectionLost: Bool)
    case connected(clientLabel: String)
    case streaming(clientLabel: String)
    case failed(message: String)
}

/// Local playback health for the diagnostics view.
public struct OutputServerHealth: Equatable, Sendable {
    public let receivedPackets: UInt64
    /// Packets that were lost or arrived too late, so silence or a fade was played.
    public let concealedPackets: UInt64
    /// Times the output device ran out of audio.
    public let outputUnderflows: UInt64
    public let bufferedMilliseconds: Double

    public init(
        receivedPackets: UInt64, concealedPackets: UInt64,
        outputUnderflows: UInt64, bufferedMilliseconds: Double
    ) {
        self.receivedPackets = receivedPackets
        self.concealedPackets = concealedPackets
        self.outputUnderflows = outputUnderflows
        self.bufferedMilliseconds = bufferedMilliseconds
    }
}

public struct OutputServerSnapshot: Equatable, Sendable {
    public let state: OutputServerState
    public let isPaused: Bool
    public let health: OutputServerHealth?
    public let capturedAt: ContinuousClock.Instant

    public init(
        state: OutputServerState,
        isPaused: Bool = false,
        health: OutputServerHealth? = nil,
        capturedAt: ContinuousClock.Instant = .now
    ) {
        self.state = state
        self.isPaused = isPaused
        self.health = health
        self.capturedAt = capturedAt
    }

    /// The one-line status in MACOS_UX.md.
    public var statusText: String {
        switch state {
        case .stopped: "Not running"
        case .needsPairing: "Not paired"
        case .listening(connectionLost: true): "Connection lost"
        case .listening(connectionLost: false): isPaused ? "Audio paused" : "Ready to receive"
        case .connected(let client): "Connected to \(client)"
        case .streaming(let client): isPaused ? "Audio paused" : "Streaming from \(client)"
        case .failed(let message): message
        }
    }
}

/// The application-facing boundary for an Apple output-server implementation.
///
/// A concrete service composes the shared C ABI protocol core with Apple platform
/// adapters. UI code communicates through this boundary and never owns protocol
/// or real-time audio state directly.
public protocol OutputServerService: Sendable {
    func start() async
    func stop() async
    /// Silences output while keeping any connection alive.
    func setPaused(_ isPaused: Bool)
    /// Yields the current snapshot at once, then every change.
    func snapshots() -> AsyncStream<OutputServerSnapshot>
}
