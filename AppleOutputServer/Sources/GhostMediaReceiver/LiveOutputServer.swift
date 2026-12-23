#if os(macOS)
import Foundation
import GhostMediaAppleCore
import GhostMediaAudio
import os

/// Runs a `ReceiverServer` for as long as the app is open, one client after another.
/// The output device is open only during a session, so an idle app lets the Mac sleep.
public final class LiveOutputServer: OutputServerService, @unchecked Sendable {
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "audio")

    private let configuration: @Sendable () throws -> ReceiverConfiguration?
    private let output: AppleAudioOutput
    private let sink: PausableSink
    private let microphone: LiveMicrophone?
    private let camera: LiveCamera?
    private let input: LiveInput?
    private let clipboard: LiveClipboard?
    @MainActor private lazy var advertisement = OutputServerAdvertisement()
    private let lock = NSLock()

    // Guarded by lock.
    private var server: ReceiverServer?
    private var generation = 0
    private var state = OutputServerState.stopped
    private var clientLabel = "Windows client"
    private var continuations: [UUID: AsyncStream<OutputServerSnapshot>.Continuation] = [:]

    /// `configuration` is evaluated at each start, off the main thread. Nil means that no
    /// client is paired yet.
    public init(
        microphone: LiveMicrophone? = nil,
        camera: LiveCamera? = nil,
        input: LiveInput? = nil,
        clipboard: LiveClipboard? = nil,
        configuration: @escaping @Sendable () throws -> ReceiverConfiguration?
    ) throws {
        self.microphone = microphone
        self.camera = camera
        self.input = input
        self.clipboard = clipboard
        self.configuration = configuration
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
            guard isCurrent else { return }
            publish()
            let thread = Thread { [weak self] in
                Self.serve(created) { self?.sessionEnded(lost: $0, generation: current) }
            }
            thread.name = "GhostMedia control"
            thread.start()
            startHealthUpdates(generation: current)
            await advertise(port: try created.tcpPort(), generation: current)
        } catch {
            update(.failed(message: "Could not start: \(error)"), generation: current)
        }
    }

    /// Retries while the previous control thread still holds the ports. Returns nil if
    /// stopped meanwhile.
    private func open(
        _ configuration: ReceiverConfiguration, generation: Int
    ) async throws -> ReceiverServer? {
        let deadline = ContinuousClock.now + .seconds(8)
        while lock.withLock({ self.generation == generation }) {
            do {
                return try ReceiverServer(
                    configuration: configuration, sink: sink, microphone: microphone,
                    camera: camera, input: input, clipboard: clipboard,
                    onEvent: { [weak self] in self?.handle($0, generation: generation) }
                )
            } catch {
                guard ContinuousClock.now < deadline else { throw error }
                try await Task.sleep(for: .milliseconds(250))
            }
        }
        return nil
    }

    /// Silences output at once. The control thread ends at its next message or timeout,
    /// within six seconds, and then releases its ports.
    public func stop() async {
        let ending = lock.withLock { () -> ReceiverServer? in
            generation += 1
            state = .stopped
            defer { server = nil }
            return server
        }
        ending?.cancel()
        output.stop()
        publish()
        await withdrawAdvertisement()
    }

    /// Lets the PC find this Mac's address. It proves nothing; TLS does that.
    @MainActor private func advertise(port: UInt16, generation: Int) {
        guard lock.withLock({ self.generation == generation }) else { return }
        advertisement.start(configuration: OutputServerAdvertisementConfiguration(port: port))
    }

    /// Does nothing if the server has started again meanwhile.
    @MainActor private func withdrawAdvertisement() {
        guard lock.withLock({ server == nil }) else { return }
        advertisement.stop()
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

    // MARK: - Control thread

    private static func serve(_ server: ReceiverServer, sessionEnded: (_ lost: Bool) -> Void) {
        while !server.isCancelled {
            do {
                try server.serveOne(waitingUpTo: .seconds(3_600))
                sessionEnded(false)
            } catch ReceiverError.noConnection {
                continue
            } catch {
                sessionEnded(true)
                Thread.sleep(forTimeInterval: 0.1)  // Don't spin if accepting keeps failing.
            }
        }
    }

    private func handle(_ event: ReceiverEvent, generation: Int) {
        let label = lock.withLock { () -> String in
            if case .identified(let name) = event, !name.isEmpty { clientLabel = name }
            return clientLabel
        }
        switch event {
        case .connected:
            // Opened before the stream, so a slow device does not delay the first audio.
            if lock.withLock({ self.generation == generation }) { output.start() }
        case .identified, .stopped:
            update(.connected(clientLabel: label), generation: generation)
        case .started:
            update(.streaming(clientLabel: label), generation: generation)
        case .pathReady, .closed:
            break
        }
    }

    private func sessionEnded(lost: Bool, generation: Int) {
        Self.log.notice("session ended, \(lost ? "connection lost or refused" : "closed by the client", privacy: .public)")
        // A client that failed authentication never became a session worth reporting.
        let hadSession = lock.withLock {
            switch state {
            case .connected, .streaming: self.generation == generation
            default: false
            }
        }
        guard lock.withLock({ self.generation == generation }) else { return }
        output.stop()
        if hadSession { update(.listening(connectionLost: lost), generation: generation) }
    }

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
        if let metrics = lock.withLock({ server })?.metrics, let jitter = metrics.playout?.jitter {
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
        if case .streaming = state, let metrics = server?.metrics, let playout = metrics.playout {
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
