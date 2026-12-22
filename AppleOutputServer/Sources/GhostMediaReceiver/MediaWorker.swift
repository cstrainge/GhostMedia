import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge

public struct ReceiverMetrics: Equatable, Sendable {
    public internal(set) var audioPackets: UInt64 = 0
    /// Datagrams dropped for any reason before reaching the jitter buffer.
    public internal(set) var droppedDatagrams: UInt64 = 0
    /// Gaps in the speaker stream's sequence numbers: packets that never reached this app.
    public internal(set) var missingPackets: UInt64 = 0
    public internal(set) var challengesAnswered: UInt64 = 0
    public internal(set) var feedbackSent: UInt64 = 0
    public internal(set) var outputUnderflows: UInt64 = 0
    public internal(set) var microphonePacketsSent: UInt64 = 0
    public internal(set) var playout: PlayoutMetrics?
}

/// One key epoch: its keys, its replay window, and our outgoing sequence.
struct MediaEpoch {
    let epoch: UInt32
    let forward: DirectionalKeys
    let reverse: DirectionalKeys
    var replay: ReplayWindow
    var nextSequence: UInt64
    var highestReceived: UInt64?
    /// Set once a newer epoch replaces this one.
    var expiresAt: UInt64?

    init(epoch: UInt32, forward: DirectionalKeys, reverse: DirectionalKeys) throws {
        self.epoch = epoch
        self.forward = forward
        self.reverse = reverse
        replay = try ReplayWindow()
        // Random, but far enough from the top that it can never wrap.
        nextSequence = UInt64.random(in: 0...(UInt64.max >> 1))
    }
}

/// One stream's identity and live key epochs, oldest first.
private struct MediaStream {
    let id: UInt32
    let audioDirection: MediaDirection
    var epochs: [MediaEpoch]

    mutating func rekey(to epoch: MediaEpoch, oldEpochsExpireAt expiry: UInt64) {
        for index in epochs.indices { epochs[index].expiresAt = expiry }
        epochs.append(epoch)
    }

    mutating func expire(now: UInt64) {
        epochs.removeAll { $0.expiresAt.map { $0 <= now } ?? false }
    }
}

/// Bounds the packets that reach decryption (docs/04 section 1).
struct TokenBucket {
    private let ratePerSecond: Double
    private let burst: Double
    private var tokens: Double
    private var last: UInt64 = 0

    init(ratePerSecond: Double, burst: Double) {
        self.ratePerSecond = ratePerSecond
        self.burst = burst
        tokens = burst
    }

    mutating func take(nowNanoseconds: UInt64) -> Bool {
        if last != 0 {
            tokens = min(burst, tokens + Double(nowNanoseconds - last) / 1e9 * ratePerSecond)
        }
        last = nowNanoseconds
        guard tokens >= 1 else { return false }
        tokens -= 1
        return true
    }
}

/// Owns the UDP socket and playout on one thread: receive, authenticate, buffer, and
/// top up the output. The control thread only queues commands and reads snapshots.
final class MediaWorker: @unchecked Sendable {
    enum Command {
        case open(streamID: UInt32, epoch: MediaEpoch, playoutTargetMilliseconds: UInt32)
        case rekey(MediaEpoch)
        case start(firstMediaTimestamp: UInt64)
        case stop
        case close
        case openMicrophone(streamID: UInt32, epoch: MediaEpoch)
        case rekeyMicrophone(MediaEpoch)
        case startMicrophone
        case stopMicrophone
        case closeMicrophone
    }

    /// Also the longest gap between playout top-ups.
    static let pollMilliseconds: UInt32 = 2
    private static let feedbackInterval: UInt64 = 500_000_000
    private static let rekeyGrace: UInt64 = 5_000_000_000
    /// How long one authenticated challenge lets us send microphone audio.
    static let pathAuthorization: UInt64 = 30_000_000_000
    /// 50 ms. Older microphone audio is dropped rather than sent late.
    private static let microphoneQueueLimit = 10

    private let socket: UDPSocket
    private let sink: any PlayoutSink
    private let peerHost: String
    private let peerPort: UInt16
    private let sessionID: [UInt8]
    private let onMicrophoneExpired: @Sendable () -> Void
    private let clock: @Sendable () -> UInt64
    private let finished = DispatchSemaphore(value: 0)

    private let lock = NSLock()
    // Guarded by lock.
    private var commands: [Command] = []
    private var isExiting = false
    private var answeredEpoch: UInt32?
    private var answeredMicrophoneEpoch: UInt32?
    private var microphoneQueue: [MicrophonePacket] = []
    private var published = ReceiverMetrics()
    private var failure: String?

    // Confined to the worker thread.
    private var engine: PlayoutEngine?
    private var speakers: MediaStream?
    private var microphone: MediaStream?
    private var isMicrophoneStarted = false
    private var microphoneAuthorizedUntil: UInt64 = 0
    private var firstTimestamp: UInt64?
    private var budget = TokenBucket(ratePerSecond: 300, burst: 600)
    private var metrics = ReceiverMetrics()
    private var nextFeedback: UInt64 = 0
    private var nextPublish: UInt64 = 0
    private var reported = (played: UInt64(0), concealed: UInt64(0), late: UInt64(0), underflows: UInt64(0))

    init(
        socket: UDPSocket, sink: any PlayoutSink,
        peerHost: String, peerPort: UInt16, sessionID: [UInt8],
        onMicrophoneExpired: @escaping @Sendable () -> Void = {},
        clock: @escaping @Sendable () -> UInt64 = { DispatchTime.now().uptimeNanoseconds }
    ) {
        self.socket = socket
        self.sink = sink
        self.peerHost = peerHost
        self.peerPort = peerPort
        self.sessionID = sessionID
        self.onMicrophoneExpired = onMicrophoneExpired
        self.clock = clock
    }

    func start() {
        let thread = Thread { [self] in
            Self.requestRealTimeScheduling()
            do { try run() } catch { lock.withLock { failure = "\(error)" } }
            finished.signal()
        }
        thread.name = "GhostMedia media"
        thread.qualityOfService = .userInteractive
        thread.start()
    }

    /// Stops accepting media without waiting for the thread.
    func requestExit() { lock.withLock { isExiting = true } }

    /// Waits for the thread to end, so the socket and sink are free afterwards.
    func shutDown() {
        requestExit()
        finished.wait()
    }

    /// Applied before any datagram that arrives after this call.
    func send(_ command: Command) { lock.withLock { commands.append(command) } }

    /// The newest epoch whose path challenge was answered.
    var answeredPathEpoch: UInt32? { lock.withLock { answeredEpoch } }
    var answeredMicrophonePathEpoch: UInt32? { lock.withLock { answeredMicrophoneEpoch } }

    /// Queues captured audio from any thread. It is sent only while the stream is started
    /// and its path is authorized.
    func sendMicrophone(_ packet: MicrophonePacket) {
        lock.withLock {
            if microphoneQueue.count == Self.microphoneQueueLimit { microphoneQueue.removeFirst() }
            microphoneQueue.append(packet)
        }
    }

    var latestMetrics: ReceiverMetrics { lock.withLock { published } }
    var failureDescription: String? { lock.withLock { failure } }

    // MARK: - Worker thread

    /// The output runs dry if this thread is late, so ask for the scheduling class that
    /// audio threads use. If refused, it keeps its user-interactive priority.
    private static func requestRealTimeScheduling() {
        var timebase = mach_timebase_info_data_t()
        guard mach_timebase_info(&timebase) == KERN_SUCCESS else { return }
        func ticks(milliseconds: Double) -> UInt32 {
            UInt32(milliseconds * 1e6 * Double(timebase.denom) / Double(timebase.numer))
        }
        var policy = thread_time_constraint_policy_data_t(
            period: ticks(milliseconds: 5), computation: ticks(milliseconds: 1),
            constraint: ticks(milliseconds: 4), preemptible: 1
        )
        let count = MemoryLayout<thread_time_constraint_policy_data_t>.size
            / MemoryLayout<integer_t>.size
        withUnsafeMutablePointer(to: &policy) {
            $0.withMemoryRebound(to: integer_t.self, capacity: count) {
                _ = thread_policy_set(
                    pthread_mach_thread_np(pthread_self()),
                    thread_policy_flavor_t(THREAD_TIME_CONSTRAINT_POLICY),
                    $0, mach_msg_type_number_t(count)
                )
            }
        }
    }

    private func now() -> UInt64 { clock() }

    private func run() throws {
        while true {
            let began = now()
            let received = socket.receive()
            let time = now()
            if received == nil, time - began < 500_000 {
                // A socket error rather than the poll timeout; don't spin on it.
                Thread.sleep(forTimeInterval: 0.001)
            }
            let (pending, captured, exiting) = lock.withLock {
                defer {
                    commands.removeAll()
                    microphoneQueue.removeAll(keepingCapacity: true)
                }
                return (commands, microphoneQueue, isExiting)
            }
            for command in pending { try apply(command, now: time) }
            if exiting { break }

            if let received {
                let isPeer = received.host == peerHost && received.port == peerPort
                if !isPeer || !budget.take(nowNanoseconds: time)
                    || !accept(received.datagram, now: time) {
                    metrics.droppedDatagrams += 1
                }
            }
            speakers?.expire(now: time)
            microphone?.expire(now: time)
            serviceMicrophone(captured, now: time)
            try engine?.service(nowNanoseconds: time)
            if firstTimestamp != nil, time >= nextFeedback {
                nextFeedback = time + Self.feedbackInterval
                try sendFeedback()
            }
            if time >= nextPublish {
                nextPublish = time + 200_000_000
                try publish()
            }
        }
        try publish()
    }

    private func publish() throws {
        metrics.playout = try engine?.metrics()
        metrics.outputUnderflows = sink.underflowEvents
        lock.withLock { published = metrics }
    }

    private func apply(_ command: Command, now: UInt64) throws {
        switch command {
        case .open(let id, let epoch, let target):
            engine = try PlayoutEngine(sink: sink, playoutTargetMilliseconds: target)
            speakers = MediaStream(id: id, audioDirection: .windowsToApple, epochs: [epoch])
            firstTimestamp = nil
        case .rekey(let epoch):
            speakers?.rekey(to: epoch, oldEpochsExpireAt: now + Self.rekeyGrace)
        case .start(let timestamp):
            // A repeated start with the same timestamp changes nothing.
            guard firstTimestamp != timestamp else { return }
            firstTimestamp = timestamp
            nextFeedback = now + Self.feedbackInterval
            reported = (0, 0, 0, sink.underflowEvents)
            if let jitter = try engine?.metrics().jitter {
                reported.played = jitter.playedPackets
                reported.concealed = jitter.concealedPackets
                reported.late = jitter.latePackets
            }
            try engine?.start(nowNanoseconds: now)
        case .stop:
            firstTimestamp = nil
            try engine?.stop()
        case .close:
            firstTimestamp = nil
            try engine?.stop()
            speakers = nil  // Drops the keys.
        case .openMicrophone(let id, let epoch):
            microphone = MediaStream(id: id, audioDirection: .appleToWindows, epochs: [epoch])
            isMicrophoneStarted = false
            microphoneAuthorizedUntil = 0
            lock.withLock { answeredMicrophoneEpoch = nil }
        case .rekeyMicrophone(let epoch):
            microphone?.rekey(to: epoch, oldEpochsExpireAt: now + Self.rekeyGrace)
        case .startMicrophone:
            isMicrophoneStarted = true
        case .stopMicrophone:
            isMicrophoneStarted = false
        case .closeMicrophone:
            isMicrophoneStarted = false
            microphone = nil
        }
    }

    private func serviceMicrophone(_ packets: [MicrophonePacket], now: UInt64) {
        guard isMicrophoneStarted, let stream = microphone else { return }
        guard now < microphoneAuthorizedUntil else {
            isMicrophoneStarted = false
            onMicrophoneExpired()
            return
        }
        // Use new keys only once Windows has proved that it has them.
        let answered = lock.withLock { answeredMicrophoneEpoch }
        guard let index = stream.epochs.firstIndex(where: { $0.epoch == answered }) else { return }
        for packet in packets {
            if send(
                kind: .audio, payload: packet.payload, timestamp: packet.timestamp,
                stream: \.microphone, epochIndex: index
            ) { metrics.microphonePacketsSent += 1 }
        }
    }

    /// Returns false if the datagram was dropped. Nothing changes unless it authenticates.
    private func accept(_ datagram: Data, now: UInt64) -> Bool {
        guard let header = try? ProtocolCore.decodeMediaHeader(from: datagram),
              header.direction == .windowsToApple, header.sessionID == sessionID
        else { return false }
        guard var stream = header.streamID == microphone?.id ? microphone : speakers,
              (try? ProtocolCore.checkStream(
                header, streamID: stream.id, audioDirection: stream.audioDirection
              )) != nil,
              let index = stream.epochs.firstIndex(where: { $0.epoch == header.keyEpoch })
        else { return false }

        let key: Data
        switch header.kind {
        case .audio: key = stream.epochs[index].forward.mediaKey
        case .pathChallenge: key = stream.epochs[index].forward.pathKey
        default: return false
        }
        guard let payload = try? ProtectedMedia.open(datagram, header: header, key: key),
              (try? stream.epochs[index].replay.accept(sequence: header.sequence)) == .accepted
        else { return false }
        let isMicrophone = stream.audioDirection == .appleToWindows
        if !isMicrophone {
            if let highest = stream.epochs[index].highestReceived, header.sequence < highest {
                if metrics.missingPackets > 0 { metrics.missingPackets -= 1 }  // Only delayed.
            } else {
                let highest = stream.epochs[index].highestReceived ?? header.sequence &- 1
                metrics.missingPackets &+= header.sequence &- highest &- 1
                stream.epochs[index].highestReceived = header.sequence
            }
        }
        if isMicrophone { microphone = stream } else { speakers = stream }

        if header.kind == .pathChallenge {
            guard payload.count == 12 else { return false }
            // Record it first: stream.start can arrive as soon as the reply is sent.
            if isMicrophone {
                microphoneAuthorizedUntil = now + Self.pathAuthorization
                // An older epoch's late challenge must not move sending back to old keys.
                lock.withLock {
                    answeredMicrophoneEpoch = max(answeredMicrophoneEpoch ?? 0, header.keyEpoch)
                }
            } else {
                lock.withLock { answeredEpoch = header.keyEpoch }
            }
            if send(
                kind: .pathResponse, payload: payload,
                stream: isMicrophone ? \.microphone : \.speakers, epochIndex: index
            ) { metrics.challengesAnswered += 1 }
            return true
        }

        // Late packets from before a restart must not enter the new timeline.
        guard let firstTimestamp, let engine,
              Int64(bitPattern: header.mediaTimestamp &- firstTimestamp) >= 0,
              let result = try? engine.insert(
                mediaTimestamp: header.mediaTimestamp, payload: payload, nowNanoseconds: now
              ),
              result == .accepted || result == .discontinuity
        else { return false }
        metrics.audioPackets += 1
        return true
    }

    private func send(
        kind: MediaKind, payload: Data, timestamp: UInt64 = 0,
        stream path: ReferenceWritableKeyPath<MediaWorker, MediaStream?>, epochIndex index: Int
    ) -> Bool {
        guard let stream = self[keyPath: path] else { return false }
        let epoch = stream.epochs[index]
        self[keyPath: path]?.epochs[index].nextSequence += 1  // Consumed even if sending fails.
        let header = MediaHeader(
            kind: kind, sessionID: sessionID, streamID: stream.id,
            direction: .appleToWindows, keyEpoch: epoch.epoch, sequence: epoch.nextSequence,
            mediaTimestamp: timestamp, payloadLength: UInt32(payload.count)
        )
        let key = kind == .pathResponse ? epoch.reverse.pathKey : epoch.reverse.mediaKey
        guard let datagram = try? ProtectedMedia.seal(header: header, plaintext: payload, key: key)
        else { return false }
        return socket.send(datagram, host: peerHost, port: peerPort)
    }

    private func sendFeedback() throws {
        guard let engine, let stream = speakers, let index = stream.epochs.indices.last
        else { return }
        let state = try engine.metrics()
        let jitter = state.jitter
        let underflows = sink.underflowEvents
        let concealed = jitter.concealedPackets - reported.concealed
        let expected = concealed + jitter.playedPackets - reported.played
        let late = jitter.latePackets - reported.late
        func permille(_ part: UInt64) -> UInt16 {
            expected == 0 ? 0 : UInt16(min(1_000, part * 1_000 / expected))
        }
        var flags: UInt32 = sink.route != nil ? 1 : 0
        if underflows != reported.underflows { flags |= 2 }

        var payload = Data()
        func append<T: FixedWidthInteger>(_ value: T) {
            withUnsafeBytes(of: value.bigEndian) { payload.append(contentsOf: $0) }
        }
        append(stream.id)
        append(stream.epochs[index].epoch)
        append(state.renderedMediaTimestamp ?? 0)
        append(UInt32(max(0, state.targetMilliseconds) * 1_000))
        append(UInt32(max(0, state.bufferedMilliseconds) * 1_000))
        append(permille(concealed))
        append(permille(late))
        append(flags)
        if send(kind: .feedback, payload: payload, stream: \.speakers, epochIndex: index) {
            metrics.feedbackSent += 1
        }
        reported = (jitter.playedPackets, jitter.concealedPackets, jitter.latePackets, underflows)
    }
}
