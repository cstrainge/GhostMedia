import GhostMediaAppleCore
import GhostMediaProtocolBridge
import Observation

/// Main-actor view state fed by an `OutputServerService`.
@MainActor
@Observable
public final class OutputServerModel {
    /// Without health, because each change makes macOS redraw the menu bar icon, which is costly.
    public private(set) var snapshot = OutputServerSnapshot(state: .stopped)
    /// Changes every second while sound plays. Only an open window shows it.
    public private(set) var health: OutputServerHealth?
    public private(set) var pairing: PairingStatus?
    public private(set) var pairingError: String?
    /// Shown prominently, for example while public test keys are in use.
    public let warning: String?

    @ObservationIgnored private let service: (any OutputServerService)?
    @ObservationIgnored private let pairingService: (any PairingService)?

    /// A nil service shows `unavailableReason` and starts nothing.
    public init(
        service: (any OutputServerService)?, pairing: (any PairingService)? = nil,
        warning: String? = nil, unavailableReason: String = ""
    ) {
        self.service = service
        pairingService = pairing
        self.warning = warning
        if service == nil { snapshot = OutputServerSnapshot(state: .failed(message: unavailableReason)) }
    }

    public var canControlAudio: Bool { service != nil }
    public var routing: (any RoutingService)? { service as? any RoutingService }

    /// Starts the service and follows it until the task is cancelled.
    public func run() async {
        guard let service else { return }
        await loadPairing()
        let snapshots = service.snapshots()
        await service.start()
        for await snapshot in snapshots { show(snapshot) }
    }

    /// What the sound from other computers is doing.
    var soundText: String {
        if snapshot.isPaused { return "Paused" }
        return switch snapshot.state {
        case .streaming(let name): "Playing from \(name)"
        case .connected: "Ready"
        case .listening, .needsPairing: "Waiting for the other computer"
        case .stopped, .failed: "Not running"
        }
    }

    func show(_ next: OutputServerSnapshot) {
        // A computer may have told its own name since the pairing was read.
        if snapshot.state != next.state { Task { await loadPairing() } }
        if health != next.health { health = next.health }
        let next = next.withoutHealth
        if snapshot != next { snapshot = next }
    }

    public func togglePause() { service?.setPaused(!snapshot.isPaused) }
    public func toggleMicrophoneMute() {
        guard let microphone = snapshot.microphone else { return }
        service?.setMicrophoneMuted(!microphone.isMuted)
    }
    public func stop() async { await service?.stop() }

    // MARK: - Pairing

    /// Returns the canonical ID to compare, or nil after setting `pairingError`.
    func checkPeerID(_ text: String) async -> String? {
        var result: String?
        await reportingErrors { result = try await $0.canonicalPeerID(from: text) }
        return result
    }

    func approveComputer(peerID: String, as role: PairingRole) async {
        // Another computer for this hub does not disturb the others.
        if role == .isHub, pairing?.isHub == true {
            await reportingErrors { try await $0.approve(peerID: peerID, as: role) }
            return await loadPairing()
        }
        await whileStopped { try await $0.approve(peerID: peerID, as: role) }
    }

    func removeComputer(peerID: String) async {
        await reportingErrors { try await $0.remove(peerID: peerID) }
        await loadPairing()
    }

    /// Someone may join or leave while the window is open.
    func followPairing() async {
        while !Task.isCancelled {
            await loadPairing()
            try? await Task.sleep(for: .seconds(1))
        }
    }

    func forgetComputer() async {
        await whileStopped { try await $0.forget() }
    }

    func setStopped(_ device: StoppableDevice, _ isStopped: Bool) async {
        await reportingErrors { try await $0.setStopped(device, isStopped) }
    }

    func selectCamera(id: String) { service?.selectCamera(id: id) }

    /// An open session could otherwise bring back what is being forgotten.
    private func whileStopped(_ body: (any PairingService) async throws -> Void) async {
        await service?.stop()
        await reportingErrors(body)
        await loadPairing()
        await service?.start()
    }

    private func loadPairing() async {
        guard let pairingService else { return }
        do {
            let next = try await pairingService.status()
            if pairing != next { pairing = next }
        } catch {
            pairingError = "Could not read the Keychain: \(error)"
        }
    }

    private func reportingErrors(_ body: (any PairingService) async throws -> Void) async {
        guard let pairingService else { return }
        pairingError = nil
        do { try await body(pairingService) } catch let error as PairingInputError {
            pairingError = error.message
        } catch {
            pairingError = "Could not update pairing: \(error)"
        }
    }

    public var menuBarSymbol: String {
        switch snapshot.state {
        case .streaming: snapshot.isPaused ? "speaker.slash" : "hifispeaker.2.fill"
        case .connected: "hifispeaker.2.fill"
        case .listening, .stopped, .needsPairing: "hifispeaker.2"
        case .failed: "exclamationmark.triangle"
        }
    }
}
