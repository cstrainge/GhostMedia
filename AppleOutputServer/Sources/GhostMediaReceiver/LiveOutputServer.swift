#if os(macOS)
import AVFoundation
import Foundation
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import os

/// Keeps this Mac in its group for as long as the app is open, and tells the others where it is.
/// The output device is open only during a session, so an idle app lets the Mac sleep.
public final class LiveOutputServer: OutputServerService, RoutingService, @unchecked Sendable {
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "audio")

    private let configuration: @Sendable () throws -> MemberConfiguration?
    private let output: AppleAudioOutput
    private let sink: PausableSink
    private let microphone: LiveMicrophone?
    private let camera: LiveCamera?
    private let input: LiveInput?
    private let clipboard: LiveClipboard?
    private let own = OwnDevices()
    private let melody = MelodySource()
    private let name: String
    @MainActor private lazy var advertisement = OutputServerAdvertisement()
    @MainActor private lazy var browser = ComputerBrowser()
    private let lock = NSLock()

    // Guarded by lock.
    private var server: MemberServer?
    /// Where other computers announce GhostMedia.
    private var found: [MemberNetwork.Address] = []
    private var generation = 0
    private var asked: Set<DeviceKind> = []
    private var state = OutputServerState.stopped
    private var continuations: [UUID: AsyncStream<OutputServerSnapshot>.Continuation] = [:]

    /// `name` is public, so it must not identify the owner or this Mac.
    /// `configuration` is evaluated at each start, off the main thread. Nil means that no
    /// computer is approved yet.
    public init(
        microphone: LiveMicrophone? = nil,
        camera: LiveCamera? = nil,
        input: LiveInput? = nil,
        clipboard: LiveClipboard? = nil,
        name: String = "GhostMedia",
        configuration: @escaping @Sendable () throws -> MemberConfiguration?
    ) throws {
        self.microphone = microphone
        self.camera = camera
        self.input = input
        self.clipboard = clipboard
        self.configuration = configuration
        self.name = name
        output = try AppleAudioOutput()
        sink = PausableSink(output)
        // Opening and closing the microphone disturbs the speakers, so record how much.
        let logTotals = { @Sendable [output] (moment: String) in
            let totals = output.statistics
            Self.log.notice("""
                microphone \(moment, privacy: .public); totals: \
                \(totals.deviceRestarts) speaker restarts, \(totals.underflowEvents) underflows, \
                \(totals.overflowFrames) dropped frames
                """)
        }
        microphone?.observe { [weak self] in
            self?.publish()
            logTotals("changed, live: \(self?.microphone?.isRunning ?? false)")
        }
        camera?.observe { [weak self] in self?.publish() }
        input?.observe { [weak self] in self?.publish() }
        clipboard?.observe { [weak self] in self?.publish() }
        microphone?.observeDeviceChange { [weak self, output] isChanging in
            output.setQuiet(isChanging)
            logTotals(isChanging ? "device changing" : "device settled")
            self?.logTotals()
        }
    }

    public func start() async {
        let current = lock.withLock { () -> Int? in
            switch state {
            case .stopped, .needsPairing, .failed: break
            default: return nil
            }
            generation += 1
            state = .listening(connectionLost: false)
            return generation
        }
        guard let current else { return }
        do {
            guard let configuration = try configuration() else {
                return update(.needsPairing, generation: current)
            }
            guard let created = try await open(configuration, generation: current) else { return }
            let isCurrent = lock.withLock { () -> Bool in
                if generation == current { server = created }
                return generation == current
            }
            guard isCurrent else { return await Self.end(created) }
            follow(created.peers, nil, generation: current)
            publish()
            startHealthUpdates(generation: current)
            await announce(port: try created.port(), generation: current)
        } catch {
            update(.failed(message: "Could not start: \(error)"), generation: current)
        }
    }

    /// Retries while something still holds the ports. Returns nil if stopped meanwhile.
    private func open(
        _ configuration: MemberConfiguration, generation: Int
    ) async throws -> MemberServer? {
        let deadline = ContinuousClock.now + .seconds(8)
        while lock.withLock({ self.generation == generation }) {
            do {
                return try MemberServer(
                    configuration.server, sink: sink,
                    devices: .init(
                        list: { [own] in own.list() }, microphone: microphone, camera: camera,
                        clipboard: clipboard, input: input, sound: melody),
                    find: { [weak self] in self?.addresses ?? [] },
                    onEvent: { [weak self] in self?.handle($0, generation: generation) }
                )
            } catch {
                guard ContinuousClock.now < deadline else { throw error }
                try await Task.sleep(for: .milliseconds(250))
            }
        }
        return nil
    }

    /// Silences output at once, and says goodbye to the others within two seconds.
    public func stop() async {
        let ending = lock.withLock { () -> MemberServer? in
            generation += 1
            state = .stopped
            defer { server = nil }
            return server
        }
        output.stop()
        publish()
        await withdraw()
        if let ending { await Self.end(ending) }
    }

    /// Waits without holding up one of Swift's shared threads.
    private static func end(_ server: MemberServer) async {
        await withCheckedContinuation { ended in
            Thread {
                server.stop()
                ended.resume()
            }.start()
        }
    }

    // MARK: - Finding each other

    /// Lets the others find this Mac's address, and finds theirs. Neither proves anything; TLS
    /// does that.
    @MainActor private func announce(port: UInt16, generation: Int) {
        guard lock.withLock({ self.generation == generation }) else { return }
        advertisement.start(configuration: OutputServerAdvertisementConfiguration(name: name, port: port))
        browser.onChange = { [weak self] computers in
            guard let self else { return }
            let found = computers.filter { $0.version == OutputServerAdvertisement.version }.flatMap { computer in
                computer.hosts.map { MemberNetwork.Address(host: $0, port: computer.port) }
            }
            let server = lock.withLock { () -> MemberServer? in
                self.found = found
                return self.server
            }
            server?.lookNow()
        }
        browser.start()
    }

    /// Does nothing if the server has started again meanwhile.
    @MainActor private func withdraw() {
        guard lock.withLock({ server == nil }) else { return }
        advertisement.stop()
        browser.stop()
    }

    /// Without this Mac's own announcement.
    private var addresses: [MemberNetwork.Address] {
        let (found, port) = lock.withLock { (self.found, try? server?.port()) }
        let own = Set(LocalNetwork.current().map { LocalNetwork.text($0.address) })
        return found.filter { $0.port != port || !own.contains($0.host) }
    }

    public func routing() -> RoutingStatus? { lock.withLock { server }?.routing() }

    public func change(_ seen: RoutingStatus, adding: [GroupRoute], removing: [GroupRoute]) throws {
        guard let server = lock.withLock({ server }) else { throw GroupEditError.outdated }
        try server.change(seen, adding: adding, removing: removing)
    }

    public func setPaused(_ isPaused: Bool) {
        sink.isPaused = isPaused
        publish()
    }

    public func setMicrophoneMuted(_ isMuted: Bool) { microphone?.setMuted(isMuted) }

    public func selectCamera(id: String) { camera?.select(cameraID: id) }

    public func snapshots() -> AsyncStream<OutputServerSnapshot> {
        AsyncStream(bufferingPolicy: .bufferingNewest(1)) { continuation in
            let id = UUID()
            continuation.onTermination = { [weak self] _ in
                guard let self else { return }
                lock.withLock { _ = continuations.removeValue(forKey: id) }
            }
            lock.withLock {
                continuations[id] = continuation
                continuation.yield(snapshotWhileLocked())
            }
        }
    }

    // MARK: - Sessions

    /// Runs on the session's thread.
    private func handle(_ event: MemberServer.Event, generation: Int) {
        guard lock.withLock({ self.generation == generation }) else { return }
        switch event {
        case .joined(let label):
            Self.log.notice("session with \(label, privacy: .private) began")
            // Opened before the stream, so a slow device does not delay the first audio.
            output.start()
        case .left(_, let why):
            Self.log.notice("session ended: \(why, privacy: .public)")
        case .changed: break
        case .needs(let kinds): return askMacOS(for: kinds)
        }
        // The first session may begin before `start` has the server.
        guard let peers = lock.withLock({ server })?.peers else { return }
        follow(peers, event, generation: generation)
    }

    /// Asks once for each kind while the app runs. macOS remembers the answer for the microphone
    /// and camera, and shows its question about Accessibility only until it is given.
    private func askMacOS(for kinds: Set<DeviceKind>) {
        let new = lock.withLock { () -> Set<DeviceKind> in
            defer { asked.formUnion(kinds) }
            return kinds.subtracting(asked)
        }
        for kind in new {
            switch kind {
            case .microphone where microphone?.isPermitted == true: AVCaptureDevice.requestAccess(for: .audio) { _ in }
            case .camera where camera?.isPermitted == true: AVCaptureDevice.requestAccess(for: .video) { _ in }
            case .input where input?.status.isAllowed == true: _ = input?.requestAccess()
            case .clipboard where clipboard?.isPermitted == true: clipboard?.requestReading()
            default: lock.withLock { _ = asked.remove(kind) }  // Stopped: ask when it is used again.
            }
        }
    }

    private func follow(_ peers: [MemberServer.Peer], _ event: MemberServer.Event?, generation: Int) {
        let next: OutputServerState
        if let playing = peers.first(where: { !$0.playing.isEmpty }) {
            next = .streaming(clientLabel: playing.label)
        } else if let peer = peers.first {
            next = .connected(clientLabel: peer.label)
        } else if case .left(_, let why)? = event {
            output.stop()
            next = .listening(connectionLost: !Self.orderly.contains(why))
        } else { return }
        update(next, generation: generation)
    }

    /// Reasons to end a session that are no failure.
    private static let orderly: Set<String> = ["goodbye", "duplicate", "removed"]

    // MARK: - Snapshots

    private func startHealthUpdates(generation: Int) {
        Task.detached(priority: .utility) { [weak self] in
            var seconds = 0
            while true {
                try? await Task.sleep(for: .seconds(1))
                guard let self, lock.withLock({ self.generation == generation }) else { return }
                guard case .streaming = lock.withLock({ self.state }) else { continue }
                publish()
                seconds += 1
                if seconds % 60 == 0 { logTotals() }
            }
        }
    }

    /// Running totals, so that two lines give the rate between them.
    private func logTotals() {
        for metrics in lock.withLock({ server })?.peers.map(\.metrics) ?? [] {
            guard let jitter = metrics.playout?.jitter else { continue }
            Self.log.notice("""
                audio totals: \(metrics.audioPackets) received, \(metrics.missingPackets) missing, \
                \(metrics.droppedDatagrams) dropped (\(jitter.earlyPackets) early, \
                \(jitter.latePackets) late), \(jitter.concealedPackets) concealed, \
                \(jitter.reprimes) reprimes, \(metrics.outputUnderflows) underflows
                """)
        }
        if let video = camera?.statistics {
            Self.log.notice("""
                video totals: \(video.sentFrames) frames sent, \(video.skippedPictures) skipped, \
                \(video.sentBytes) bytes
                """)
        }
    }

    private func update(_ newState: OutputServerState, generation: Int) {
        lock.withLock { if self.generation == generation { state = newState } }
        publish()
    }

    private func publish() {
        lock.withLock {
            let snapshot = snapshotWhileLocked()
            for continuation in continuations.values { continuation.yield(snapshot) }
        }
    }

    private func snapshotWhileLocked() -> OutputServerSnapshot {
        var health: OutputServerHealth?
        if case .streaming = state, let metrics = server?.peers.first(where: { !$0.playing.isEmpty })?.metrics,
           let playout = metrics.playout {
            health = OutputServerHealth(
                receivedPackets: metrics.audioPackets,
                concealedPackets: playout.jitter.concealedPackets,
                outputUnderflows: metrics.outputUnderflows,
                bufferedMilliseconds: playout.bufferedMilliseconds
            )
        }
        return OutputServerSnapshot(
            state: state, isPaused: sink.isPaused, health: health, microphone: microphone?.status,
            camera: camera?.status, control: input?.status, clipboard: clipboard?.status
        )
    }
}
#endif
