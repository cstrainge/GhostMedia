import GhostMediaAppleCore
import Observation

/// Main-actor view state fed by an `OutputServerService`.
@MainActor
@Observable
public final class OutputServerModel {
    public private(set) var snapshot = OutputServerSnapshot(state: .stopped)
    /// Shown prominently, for example while public test keys are in use.
    public let warning: String?

    @ObservationIgnored private let service: (any OutputServerService)?

    /// A nil service shows `unavailableReason` and starts nothing.
    public init(
        service: (any OutputServerService)?, warning: String? = nil, unavailableReason: String = ""
    ) {
        self.service = service
        self.warning = warning
        if service == nil { snapshot = OutputServerSnapshot(state: .failed(message: unavailableReason)) }
    }

    public var canControlAudio: Bool { service != nil }

    /// Starts the service and follows it until the task is cancelled.
    public func run() async {
        guard let service else { return }
        let snapshots = service.snapshots()
        await service.start()
        for await snapshot in snapshots { self.snapshot = snapshot }
    }

    public func togglePause() { service?.setPaused(!snapshot.isPaused) }
    public func stop() async { await service?.stop() }

    public var menuBarSymbol: String {
        switch snapshot.state {
        case .streaming: snapshot.isPaused ? "speaker.slash" : "hifispeaker.2.fill"
        case .connected: "hifispeaker.2.fill"
        case .listening, .stopped: "hifispeaker.2"
        case .failed: "exclamationmark.triangle"
        }
    }
}
