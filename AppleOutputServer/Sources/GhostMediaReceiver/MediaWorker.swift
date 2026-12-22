import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge

public struct ReceiverMetrics: Equatable, Sendable {
    public internal(set) var audioPackets: UInt64 = 0
    /// Datagrams dropped for any reason before reaching the jitter buffer.
    public internal(set) var droppedDatagrams: UInt64 = 0
    public internal(set) var challengesAnswered: UInt64 = 0
    public internal(set) var feedbackSent: UInt64 = 0
    public internal(set) var outputUnderflows: UInt64 = 0
    public internal(set) var playout: PlayoutMetrics?
}

/// One key epoch: its keys, its replay window, and our outgoing sequence.
struct MediaEpoch {
    let epoch: UInt32
    let forward: DirectionalKeys
    let reverse: DirectionalKeys
    var replay: ReplayWindow
    var nextSequence: UInt64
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
    }

    /// Also the longest gap between playout top-ups.
    static let pollMilliseconds: UInt32 = 2
    private static let feedbackInterval: UInt64 = 500_000_000
    private static let rekeyGrace: UInt64 = 5_000_000_000

    private let socket: UDPSocket
    private let sink: any PlayoutSink
    private let peerHost: String
    private let peerPort: UInt16
    private let sessionID: [UInt8]
    private let finished = DispatchSemaphore(value: 0)

    private let lock = NSLock()
    // Guarded by lock.
    private var commands: [Command] = []
    private var isExiting = false
    private var answeredEpoch: UInt32?
    private var published = ReceiverMetrics()
    private var failure: String?

    // Confined to the worker thread.
    private var engine: PlayoutEngine?
    private var streamID: UInt32 = 0
    private var epochs: [MediaEpoch] = []
    private var firstTimestamp: UInt64?
    private var budget = TokenBucket(ratePerSecond: 300, burst: 600)
    private var metrics = ReceiverMetrics()
    private var nextFeedback: UInt64 = 0
    private var nextPublish: UInt64 = 0
    private var reported = (played: UInt64(0), concealed: UInt64(0), late: UInt64(0), underflows: UInt64(0))

    init(
        socket: UDPSocket, sink: any PlayoutSink,
        peerHost: String, peerPort: UInt16, sessionID: [UInt8]
    ) {
        self.socket = socket
        self.sink = sink
        self.peerHost = peerHost
        self.peerPort = peerPort
        self.sessionID = sessionID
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

    private func now() -> UInt64 { DispatchTime.now().uptimeNanoseconds }

    private func run() throws {
        while true {
            let began = now()
            let received = socket.receive()
            let time = now()
            if received == nil, time - began < 500_000 {
                // A socket error rather than the poll timeout; don't spin on it.
                Thread.sleep(forTimeInterval: 0.001)
            }
            let (pending, exiting) = lock.withLock {
                defer { commands.removeAll() }
                return (commands, isExiting)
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
            epochs.removeAll { $0.expiresAt.map { $0 <= time } ?? false }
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
            streamID = id
            epochs = [epoch]
            firstTimestamp = nil
        case .rekey(let epoch):
            for index in epochs.indices { epochs[index].expiresAt = now + Self.rekeyGrace }
            epochs.append(epoch)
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
            epochs = []  // Drops the keys.
        }
    }

    /// Returns false if the datagram was dropped. Nothing changes unless it authenticates.
    private func accept(_ datagram: Data, now: UInt64) -> Bool {
        guard let header = try? ProtocolCore.decodeMediaHeader(from: datagram),
              header.direction == .windowsToApple,
              header.sessionID == sessionID,
              header.streamID == streamID,
              let index = epochs.firstIndex(where: { $0.epoch == header.keyEpoch })
        else { return false }

        let key: Data
        switch header.kind {
        case .audio: key = epochs[index].forward.mediaKey
        case .pathChallenge: key = epochs[index].forward.pathKey
        default: return false
        }
        guard let payload = try? ProtectedMedia.open(datagram, header: header, key: key),
              (try? epochs[index].replay.accept(sequence: header.sequence)) == .accepted
        else { return false }

        if header.kind == .pathChallenge {
            guard payload.count == 12 else { return false }
            // Record it first: stream.start can arrive as soon as the reply is sent.
            lock.withLock { answeredEpoch = header.keyEpoch }
            if send(kind: .pathResponse, payload: payload, epochIndex: index) {
                metrics.challengesAnswered += 1
            }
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

    private func send(kind: MediaKind, payload: Data, epochIndex index: Int) -> Bool {
        let epoch = epochs[index]
        epochs[index].nextSequence += 1  // Consumed even if sealing or sending fails.
        let header = MediaHeader(
            kind: kind, sessionID: sessionID, streamID: streamID,
            direction: .appleToWindows, keyEpoch: epoch.epoch, sequence: epoch.nextSequence,
            mediaTimestamp: 0, payloadLength: UInt32(payload.count)
        )
        let key = kind == .feedback ? epoch.reverse.mediaKey : epoch.reverse.pathKey
        guard let datagram = try? ProtectedMedia.seal(header: header, plaintext: payload, key: key)
        else { return false }
        return socket.send(datagram, host: peerHost, port: peerPort)
    }

    private func sendFeedback() throws {
        guard let engine, let index = epochs.indices.last else { return }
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
        append(streamID)
        append(epochs[index].epoch)
        append(state.renderedMediaTimestamp ?? 0)
        append(UInt32(max(0, state.targetMilliseconds) * 1_000))
        append(UInt32(max(0, state.bufferedMilliseconds) * 1_000))
        append(permille(concealed))
        append(permille(late))
        append(flags)
        if send(kind: .feedback, payload: payload, epochIndex: index) { metrics.feedbackSent += 1 }
        reported = (jitter.playedPackets, jitter.concealedPackets, jitter.latePackets, underflows)
    }
}
