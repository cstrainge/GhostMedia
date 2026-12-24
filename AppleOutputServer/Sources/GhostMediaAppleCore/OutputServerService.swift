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

public struct MicrophoneStatus: Equatable, Sendable {
    /// The user of this Mac has not stopped it.
    public let isAllowed: Bool
    public let isMuted: Bool
    /// The device is open because an app on the client is recording.
    public let isLive: Bool

    public init(isAllowed: Bool, isMuted: Bool, isLive: Bool) {
        self.isAllowed = isAllowed
        self.isMuted = isMuted
        self.isLive = isLive
    }

    public var statusText: String {
        if !isAllowed { return "Microphone stopped" }
        if isMuted { return "Microphone muted" }
        return isLive ? "Microphone is live" : "Microphone ready"
    }
}

public struct CameraStatus: Equatable, Sendable {
    public struct Choice: Equatable, Identifiable, Sendable {
        public let id: String
        public let name: String

        public init(id: String, name: String) {
            self.id = id
            self.name = name
        }
    }

    /// The user of this Mac has not stopped it.
    public let isAllowed: Bool
    /// An app on the client is using it.
    public let isLive: Bool
    public let cameras: [Choice]
    public let selectedID: String?

    public init(isAllowed: Bool, isLive: Bool, cameras: [Choice], selectedID: String?) {
        self.isAllowed = isAllowed
        self.isLive = isLive
        self.cameras = cameras
        self.selectedID = selectedID
    }

    public var statusText: String {
        if !isAllowed { return "Camera stopped" }
        return isLive ? "Camera is live" : "Camera ready"
    }
}

public struct ControlStatus: Equatable, Sendable {
    /// The user of this Mac has not stopped it.
    public let isAllowed: Bool
    /// The client's mouse is moving this Mac's pointer now.
    public let isControlling: Bool
    /// macOS lets this app move the pointer and type.
    public let hasPermission: Bool

    public init(isAllowed: Bool, isControlling: Bool, hasPermission: Bool = true) {
        self.hasPermission = hasPermission
        self.isAllowed = isAllowed
        self.isControlling = isControlling
    }

    public var statusText: String {
        if !isAllowed { return "Control stopped" }
        if !hasPermission { return "Control needs permission from macOS" }
        return isControlling ? "The client is controlling this Mac" : "Control ready"
    }
}

public struct ClipboardStatus: Equatable, Sendable {
    /// The user of this Mac has not stopped it.
    public let isAllowed: Bool
    /// macOS lets this app read the clipboard without asking each time.
    public let mayRead: Bool
    /// Why the last paste brought nothing.
    public let problem: String?

    public init(isAllowed: Bool, mayRead: Bool, problem: String? = nil) {
        self.isAllowed = isAllowed
        self.mayRead = mayRead
        self.problem = problem
    }

    public var statusText: String {
        if !isAllowed { return "Clipboard stopped" }
        return problem ?? (mayRead ? "Clipboard shared" : "Only what the client copies is shared")
    }
}

public struct OutputServerSnapshot: Equatable, Sendable {
    public let state: OutputServerState
    public let isPaused: Bool
    public let health: OutputServerHealth?
    /// Nil if this service has no microphone.
    public let microphone: MicrophoneStatus?
    /// Nil if this service has no camera.
    public let camera: CameraStatus?
    /// Nil if this service cannot be controlled.
    public let control: ControlStatus?
    /// Nil if this service cannot share the clipboard.
    public let clipboard: ClipboardStatus?
    public let capturedAt: ContinuousClock.Instant

    public init(
        state: OutputServerState,
        isPaused: Bool = false,
        health: OutputServerHealth? = nil,
        microphone: MicrophoneStatus? = nil,
        camera: CameraStatus? = nil,
        control: ControlStatus? = nil,
        clipboard: ClipboardStatus? = nil,
        capturedAt: ContinuousClock.Instant = .now
    ) {
        self.state = state
        self.isPaused = isPaused
        self.health = health
        self.microphone = microphone
        self.camera = camera
        self.control = control
        self.clipboard = clipboard
        self.capturedAt = capturedAt
    }

    /// The same without what changes every second.
    public var withoutHealth: OutputServerSnapshot {
        OutputServerSnapshot(
            state: state, isPaused: isPaused, microphone: microphone, camera: camera, control: control,
            clipboard: clipboard, capturedAt: capturedAt)
    }

    /// Leaves out `capturedAt`, which differs every time.
    public static func == (a: Self, b: Self) -> Bool {
        a.state == b.state && a.isPaused == b.isPaused && a.health == b.health
            && a.microphone == b.microphone && a.camera == b.camera && a.control == b.control
            && a.clipboard == b.clipboard
    }

    /// The one-line status in MACOS_UX.md.
    public var statusText: String {
        switch state {
        case .stopped: "Not running"
        case .needsPairing: "Not paired with a client"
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
    /// Sends nothing from the microphone. The client cannot override this.
    func setMicrophoneMuted(_ isMuted: Bool)
    /// Remembers which of this Mac's cameras to use. The client is not told.
    func selectCamera(id: String)
    /// Yields the current snapshot at once, then every change.
    func snapshots() -> AsyncStream<OutputServerSnapshot>
}
