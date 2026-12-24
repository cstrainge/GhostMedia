import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge

/// What `MediaHub` runs on its thread for one session.
protocol HubSession: AnyObject, Sendable {
    var sessionID: [UInt8] { get }
    /// Does what is due now, with the datagram for this session if one arrived. Returns false
    /// once it is over. The hub calls it every few milliseconds.
    func step(_ received: ReceivedDatagram?) -> Bool
    /// Stops accepting media without waiting for the hub's thread.
    func requestExit()
}

/// The sound and microphones of one session between members, docs/04 with the changes of docs/14.
/// Either end may send. The sender of a stream proves its path and asks for new keys. The
/// control thread only queues commands and reads events and snapshots.
///
/// In a `MediaEpoch` here, `forward` runs with the audio and `reverse` against it.
final class MemberMedia: HubSession, @unchecked Sendable {
    enum Command {
        /// This end plays what arrives.
        case receive(streamID: UInt32, epoch: MediaEpoch, playoutTargetMilliseconds: UInt32)
        /// This end sends sound or a microphone. The path of sound is proved at once, because its
        /// start waits for that. A microphone's waits for the start: before it, the other end may
        /// not have read the answer that tells it to expect the challenge.
        case transmit(streamID: UInt32, kind: DeviceKind, epoch: MediaEpoch)
        /// New keys, which come into use once the sender has proved the path with them.
        case install(streamID: UInt32, epoch: MediaEpoch)
        /// The receiver of sound gets the first timestamp from the sender. Otherwise nil.
        case start(streamID: UInt32, firstMediaTimestamp: UInt64?)
        case stop(streamID: UInt32)
        case close(streamID: UInt32)
    }

    enum Event: Equatable {
        /// The other end has answered under these keys, so audio may be sent.
        case pathReady(streamID: UInt32, keyEpoch: UInt32)
        /// It did not answer in time. The stream has been stopped here.
        case pathLost(streamID: UInt32)
        /// Ask for the next key epoch with `stream.rekey`. Repeated until it is installed.
        case rekeyDue(streamID: UInt32)
    }

    struct Timing {
        var feedbackInterval: UInt64 = 500_000_000
        /// How long the old keys stay valid after the new ones came into use.
        var rekeyGrace: UInt64 = 5_000_000_000
        var pathAuthorization: UInt64 = 30_000_000_000
        /// Leaves time for more than one attempt before the path expires.
        var pathRefresh: UInt64 = 20_000_000_000
        var challengeInterval: UInt64 = 1_000_000_000
        var challengeDeadline: UInt64 = 5_000_000_000
        /// Keys must not be older than 30 minutes.
        var rekeyAfter: UInt64 = 25 * 60 * 1_000_000_000
        var keyLifetime: UInt64 = 30 * 60 * 1_000_000_000
        var rekeyRetry: UInt64 = 10_000_000_000
    }

    /// Fewer than the 2^32 packets that one key may protect.
    private static let packetsPerEpoch: UInt64 = 1 << 31
    private static let challengesPerRound = 3
    private static let challengesPerMinute = 8
    /// 50 ms. Older audio is dropped rather than sent late.
    private static let queueLimit = 10
    /// The one in use, the next one, and one in its grace.
    private static let maximumEpochs = 3

    let sessionID: [UInt8]
    private let socket: UDPSocket
    private let mixer: PlayoutMixer  // Used only on the hub's thread.
    private let peerHost: String
    private let peerPort: UInt16
    private let ownDirection: MediaDirection
    private let timing: Timing
    private let clock: @Sendable () -> UInt64

    private let lock = NSLock()
    // Guarded by lock.
    private var commands: [Command] = []
    private var events: [Event] = []
    private var drops: [String] = []
    private var queues: [UInt32: [MicrophonePacket]] = [:]
    private var isExiting = false
    private var published = ReceiverMetrics()
    private var failure: String?

    // Confined to the hub's thread.
    private var receivers: [UInt32: Receiver] = [:]
    private var senders: [UInt32: Sender] = [:]
    private var budget = TokenBucket(ratePerSecond: 300, burst: 600)
    private var metrics = ReceiverMetrics()
    private var nextPublish: UInt64 = 0

    init(
        socket: UDPSocket, mixer: PlayoutMixer, peerHost: String, peerPort: UInt16,
        sessionID: Data, isOpener: Bool, timing: Timing = Timing(),
        clock: @escaping @Sendable () -> UInt64 = { DispatchTime.now().uptimeNanoseconds }
    ) {
        (self.socket, self.mixer, self.peerHost, self.peerPort) = (socket, mixer, peerHost, peerPort)
        self.sessionID = [UInt8](sessionID)
        // Direction 1 runs from the opener to the acceptor.
        ownDirection = isOpener ? .windowsToApple : .appleToWindows
        (self.timing, self.clock) = (timing, clock)
    }

    /// The direction of the audio in a stream, for its keys.
    func audioDirection(isSentHere: Bool) -> MediaDirection {
        isSentHere == (ownDirection == .windowsToApple) ? .windowsToApple : .appleToWindows
    }

    func requestExit() { lock.withLock { isExiting = true } }

    /// Applied before any datagram that arrives after this call.
    func send(_ command: Command) { lock.withLock { commands.append(command) } }

    func takeEvents() -> [Event] {
        lock.withLock {
            defer { events = [] }
            return events
        }
    }

    /// Queues captured audio from any thread. It is sent only while the stream is started and
    /// its path is proved.
    func transmit(_ packet: MicrophonePacket, on streamID: UInt32) {
        lock.withLock {
            guard var queue = queues[streamID] else { return }
            if queue.count == Self.queueLimit { queue.removeFirst() }
            queue.append(packet)
            queues[streamID] = queue
        }
    }

    var latestMetrics: ReceiverMetrics { lock.withLock { published } }
    var latestDrops: [String] { lock.withLock { drops } }
    var failureDescription: String? { lock.withLock { failure } }

    // MARK: - The hub's thread

    /// Key epochs, oldest first, and which of them is in use.
    private struct Keys {
        var epochs: [MediaEpoch]
        private(set) var active: UInt32

        init(_ first: MediaEpoch) { (epochs, active) = ([first], first.epoch) }

        func index(of epoch: UInt32) -> Int? { epochs.firstIndex { $0.epoch == epoch } }
        var activeIndex: Int { index(of: active)! }  // Never removed while in use.

        mutating func install(_ next: MediaEpoch) {
            guard next.epoch > epochs.last!.epoch else { return }
            epochs.append(next)
            // Installed twice without any audio in between.
            if epochs.count > maximumEpochs, let unused = epochs.firstIndex(where: { $0.epoch != active }) {
                epochs.remove(at: unused)
            }
        }

        mutating func use(_ epoch: UInt32, oldOnesExpireAt expiry: UInt64) {
            guard epoch > active else { return }
            active = epoch
            for index in epochs.indices where epochs[index].epoch < epoch && epochs[index].expiresAt == nil {
                epochs[index].expiresAt = expiry
            }
        }

        mutating func expire(now: UInt64) {
            epochs.removeAll { $0.epoch != active && $0.expiresAt.map { $0 <= now } ?? false }
        }
    }

    private struct Receiver {
        var keys: Keys
        let engine: PlayoutEngine
        let channel: any PlayoutSink
        var firstTimestamp: UInt64?
        var nextFeedback: UInt64 = 0
        var reported = (played: UInt64(0), concealed: UInt64(0), late: UInt64(0), underflows: UInt64(0))
    }

    private struct Sender {
        let kind: DeviceKind
        var keys: Keys
        var installedAt: UInt64
        var packets: UInt64 = 0  // Under the keys in use.
        var isStarted = false
        var authorizedUntil: UInt64 = 0
        var provedAt: UInt64 = 0
        var probe: Probe?
        var challenges: [UInt64] = []  // When the latest ones were sent.
        var nextRekeyRequest: UInt64 = 0
    }

    /// One attempt to prove the path.
    private struct Probe {
        let epoch: UInt32
        let began: UInt64
        var outstanding: [Data] = []
    }

    func step(_ received: ReceivedDatagram?) -> Bool {
        do {
            if try advance(received) { return true }
        } catch {
            lock.withLock { failure = "\(error)" }
        }
        // Lets the other sessions play on without this one.
        for id in Array(receivers.keys) { closeReceiver(id) }
        senders = [:]
        return false
    }

    private func advance(_ received: ReceivedDatagram?) throws -> Bool {
        let now = clock()
        let (pending, captured, exiting) = lock.withLock {
            defer {
                commands.removeAll()
                for id in queues.keys { queues[id]!.removeAll(keepingCapacity: true) }
            }
            return (commands, queues, isExiting)
        }
        for command in pending { try apply(command, now: now) }
        if exiting {
            try publish()
            return false
        }
        if let received {
            let isPeer = received.host == peerHost && received.port == peerPort
            if !isPeer || !budget.take(nowNanoseconds: now) || !accept(received, now: now) {
                metrics.droppedDatagrams += 1
                note(dropped: received, isPeer: isPeer)
            }
        }
        for id in receivers.keys {
            receivers[id]!.keys.expire(now: now)
            try receivers[id]!.engine.service(nowNanoseconds: now)
            if receivers[id]!.firstTimestamp != nil, now >= receivers[id]!.nextFeedback {
                receivers[id]!.nextFeedback = now + timing.feedbackInterval
                try sendFeedback(id)
            }
        }
        for id in Array(senders.keys) { service(sender: id, packets: captured[id] ?? [], now: now) }
        if now >= nextPublish {
            nextPublish = now + 200_000_000
            try publish()
        }
        return true
    }

    /// Keeps what is needed to explain the latest drops, without any contents.
    private func note(dropped received: ReceivedDatagram, isPeer: Bool) {
        let header = received.header, id = header.streamID
        let keys = receivers[id]?.keys ?? senders[id]?.keys
        let text = "\(header.kind) on \(id), epoch \(header.keyEpoch) of \(keys?.epochs.map(\.epoch) ?? []), "
            + "active \(keys?.active ?? 0), isPeer \(isPeer), proving \(senders[id]?.probe != nil), time \(header.mediaTimestamp)"
        lock.withLock {
            if drops.count == 20 { drops.removeFirst() }
            drops.append(text)
        }
    }

    private func publish() throws {
        // Else keep the last.
        if let first = receivers.min(by: { $0.key < $1.key }) { metrics.playout = try first.value.engine.metrics() }
        metrics.outputUnderflows = mixer.underflowEvents
        lock.withLock { published = metrics }
    }

    private func report(_ event: Event) { lock.withLock { events.append(event) } }

    private func apply(_ command: Command, now: UInt64) throws {
        switch command {
        case .receive(let id, let epoch, let target):
            closeReceiver(id)
            let channel = mixer.addChannel()
            do {
                let engine = try PlayoutEngine(sink: channel, playoutTargetMilliseconds: target)
                receivers[id] = Receiver(keys: Keys(epoch), engine: engine, channel: channel)
            } catch {
                mixer.removeChannel(channel)
                throw error
            }
        case .transmit(let id, let kind, let epoch):
            senders[id] = Sender(kind: kind, keys: Keys(epoch), installedAt: now)
            if kind == .sound { senders[id]!.probe = Probe(epoch: epoch.epoch, began: now) }
            lock.withLock { queues[id] = [] }
        case .install(let id, let epoch):
            receivers[id]?.keys.install(epoch)
            if senders[id] != nil {
                senders[id]!.keys.install(epoch)
                senders[id]!.probe = Probe(epoch: epoch.epoch, began: now)
            }
        case .start(let id, let timestamp):
            senders[id]?.isStarted = true
            // A repeated start with the same timestamp changes nothing.
            guard let timestamp, var receiver = receivers[id], receiver.firstTimestamp != timestamp else { return }
            receiver.firstTimestamp = timestamp
            receiver.nextFeedback = now + timing.feedbackInterval
            let jitter = try receiver.engine.metrics().jitter
            receiver.reported = (
                jitter.playedPackets, jitter.concealedPackets, jitter.latePackets, mixer.underflowEvents
            )
            receivers[id] = receiver
            try receiver.engine.start(nowNanoseconds: now)
        case .stop(let id):
            senders[id]?.isStarted = false
            receivers[id]?.firstTimestamp = nil
            try receivers[id]?.engine.stop()
        case .close(let id):
            closeReceiver(id)
            senders[id] = nil  // Drops the keys.
            lock.withLock { queues[id] = nil }
        }
    }

    private func closeReceiver(_ id: UInt32) {
        if let receiver = receivers.removeValue(forKey: id) { mixer.removeChannel(receiver.channel) }
    }

    // MARK: Receiving

    /// Returns false if the datagram was dropped. Nothing changes unless it authenticates.
    private func accept(_ received: ReceivedDatagram, now: UInt64) -> Bool {
        let header = received.header
        guard header.direction != ownDirection, header.sessionID == sessionID else { return false }
        if receivers[header.streamID] != nil { return acceptForReceiver(received, now: now) }
        if senders[header.streamID] != nil { return acceptForSender(received, now: now) }
        return false
    }

    /// Decrypts, and burns the sequence number only for something genuine.
    private func open(_ received: ReceivedDatagram, _ epoch: inout MediaEpoch, _ keys: DirectionalKeys) -> Data? {
        let isPath = received.header.kind == .pathChallenge || received.header.kind == .pathResponse
        guard
            let payload = try? ProtectedMedia.open(
                received.bytes, header: received.header, key: isPath ? keys.pathKey : keys.mediaKey),
            (try? epoch.replay.accept(sequence: received.header.sequence)) == .accepted
        else { return nil }
        return payload
    }

    private func acceptForReceiver(_ received: ReceivedDatagram, now: UInt64) -> Bool {
        let header = received.header, id = header.streamID
        guard var receiver = receivers[id],
            (try? ProtocolCore.checkMemberMedia(
                header, streamID: id, kind: .sound, audioDirection: audioDirection(isSentHere: false))) != nil,
            let index = receiver.keys.index(of: header.keyEpoch)
        else { return false }
        guard let payload = open(received, &receiver.keys.epochs[index], receiver.keys.epochs[index].forward)
        else { return false }
        // Challenges are numbered like audio, so they count here too.
        if let highest = receiver.keys.epochs[index].highestReceived, header.sequence < highest {
            if metrics.missingPackets > 0 { metrics.missingPackets -= 1 }  // Only delayed.
        } else {
            let highest = receiver.keys.epochs[index].highestReceived ?? header.sequence &- 1
            metrics.missingPackets &+= header.sequence &- highest &- 1
            receiver.keys.epochs[index].highestReceived = header.sequence
        }
        if header.kind == .pathChallenge {
            receivers[id] = receiver
            guard payload.count == 12 else { return false }
            if send(.pathResponse, payload, on: id, epoch: header.keyEpoch) { metrics.challengesAnswered += 1 }
            return true
        }
        // The first audio under new keys shows that the sender uses them.
        receiver.keys.use(header.keyEpoch, oldOnesExpireAt: now + timing.rekeyGrace)
        receivers[id] = receiver

        // Late packets from before a restart must not enter the new timeline.
        guard let firstTimestamp = receiver.firstTimestamp,
            Int64(bitPattern: header.mediaTimestamp &- firstTimestamp) >= 0,
            let result = try? receiver.engine.insert(
                mediaTimestamp: header.mediaTimestamp, payload: payload, nowNanoseconds: now),
            result == .accepted || result == .discontinuity
        else { return false }
        metrics.audioPackets += 1
        return true
    }

    private func sendFeedback(_ id: UInt32) throws {
        guard let receiver = receivers[id] else { return }
        let state = try receiver.engine.metrics()
        let jitter = state.jitter, reported = receiver.reported
        let underflows = mixer.underflowEvents
        let concealed = jitter.concealedPackets - reported.concealed
        let expected = concealed + jitter.playedPackets - reported.played
        let late = jitter.latePackets - reported.late
        func permille(_ part: UInt64) -> UInt16 {
            expected == 0 ? 0 : UInt16(min(1_000, part * 1_000 / expected))
        }
        var flags: UInt32 = mixer.route != nil ? 1 : 0
        if underflows != reported.underflows { flags |= 2 }

        var payload = Data()
        func append<T: FixedWidthInteger>(_ value: T) {
            withUnsafeBytes(of: value.bigEndian) { payload.append(contentsOf: $0) }
        }
        append(id)
        append(receiver.keys.active)
        append(state.renderedMediaTimestamp ?? 0)
        append(UInt32(max(0, state.targetMilliseconds) * 1_000))
        append(UInt32(max(0, state.bufferedMilliseconds) * 1_000))
        append(permille(concealed))
        append(permille(late))
        append(flags)
        if send(.feedback, payload, on: id, epoch: receiver.keys.active) { metrics.feedbackSent += 1 }
        receivers[id]!.reported = (jitter.playedPackets, jitter.concealedPackets, jitter.latePackets, underflows)
    }

    // MARK: Sending

    private func acceptForSender(_ received: ReceivedDatagram, now: UInt64) -> Bool {
        let header = received.header, id = header.streamID
        guard var sender = senders[id],
            (try? ProtocolCore.checkMemberMedia(
                header, streamID: id, kind: sender.kind, audioDirection: audioDirection(isSentHere: true))) != nil,
            let index = sender.keys.index(of: header.keyEpoch),
            let payload = open(received, &sender.keys.epochs[index], sender.keys.epochs[index].reverse)
        else { return false }
        defer { senders[id] = sender }
        guard header.kind == .pathResponse else { return true }  // Feedback.
        guard let probe = sender.probe, probe.epoch == header.keyEpoch, probe.outstanding.contains(payload)
        else { return false }
        sender.probe = nil
        sender.provedAt = now
        sender.authorizedUntil = now + timing.pathAuthorization
        if header.keyEpoch > sender.keys.active {
            sender.keys.use(header.keyEpoch, oldOnesExpireAt: now + timing.rekeyGrace)
            (sender.packets, sender.installedAt) = (0, now)
        }
        report(.pathReady(streamID: id, keyEpoch: header.keyEpoch))
        return true
    }

    private func service(sender id: UInt32, packets: [MicrophonePacket], now: UInt64) {
        guard var sender = senders[id] else { return }
        sender.keys.expire(now: now)

        // Prove the path again in good time, but only while it is needed.
        if sender.probe == nil, sender.isStarted, now >= sender.provedAt + timing.pathRefresh || now >= sender.authorizedUntil {
            sender.probe = Probe(epoch: sender.keys.active, began: now)
        }
        var isLost = false
        if var probe = sender.probe {
            sender.challenges.removeAll { $0 + 60_000_000_000 <= now }
            let isDue = now >= probe.began + UInt64(probe.outstanding.count) * timing.challengeInterval
            if now >= probe.began + timing.challengeDeadline {
                sender.probe = nil
                // Another attempt follows while the path still counts. New keys that could not
                // be proved are asked for again.
                isLost = now + timing.challengeInterval >= sender.authorizedUntil
            } else if isDue, probe.outstanding.count < Self.challengesPerRound,
                sender.challenges.count < Self.challengesPerMinute {
                let challenge = Data((0..<12).map { _ in UInt8.random(in: .min ... .max) })
                probe.outstanding.append(challenge)
                sender.challenges.append(now)
                sender.probe = probe
                senders[id] = sender
                _ = send(.pathChallenge, challenge, on: id, epoch: probe.epoch)
                sender = senders[id]!
            }
        }

        let keyAge = now - sender.installedAt
        if keyAge >= timing.keyLifetime { isLost = true }
        if isLost {
            (sender.isStarted, sender.probe, sender.authorizedUntil) = (false, nil, 0)
            senders[id] = sender
            return report(.pathLost(streamID: id))
        }
        if keyAge >= timing.rekeyAfter || sender.packets >= Self.packetsPerEpoch, sender.probe == nil,
            now >= sender.nextRekeyRequest {
            sender.nextRekeyRequest = now + timing.rekeyRetry
            report(.rekeyDue(streamID: id))
        }
        senders[id] = sender

        guard sender.isStarted, now < sender.authorizedUntil else { return }
        for packet in packets {
            if send(.audio, packet.payload, timestamp: packet.timestamp, on: id, epoch: sender.keys.active) {
                metrics.microphonePacketsSent += 1
            }
        }
        senders[id]!.packets += UInt64(packets.count)
    }

    private func send(
        _ kind: MediaKind, _ payload: Data, timestamp: UInt64 = 0, on id: UInt32, epoch number: UInt32
    ) -> Bool {
        let isSentHere = senders[id] != nil
        guard let keys = isSentHere ? senders[id]?.keys : receivers[id]?.keys, let index = keys.index(of: number)
        else { return false }
        let epoch = keys.epochs[index]
        // Used up even if sending fails.
        if isSentHere {
            senders[id]!.keys.epochs[index].nextSequence += 1
        } else {
            receivers[id]!.keys.epochs[index].nextSequence += 1
        }
        let header = MediaHeader(
            kind: kind, sessionID: sessionID, streamID: id, direction: ownDirection, keyEpoch: number,
            sequence: epoch.nextSequence, mediaTimestamp: timestamp, payloadLength: UInt32(payload.count))
        let own = isSentHere ? epoch.forward : epoch.reverse
        let isPath = kind == .pathChallenge || kind == .pathResponse
        guard let datagram = try? ProtectedMedia.seal(
            header: header, plaintext: payload, key: isPath ? own.pathKey : own.mediaKey)
        else { return false }
        return socket.send(datagram, host: peerHost, port: peerPort)
    }
}
