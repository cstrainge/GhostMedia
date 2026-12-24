import Foundation
import GhostMediaAppleSecurity
@testable import GhostMediaAudio
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

private final class Clock: @unchecked Sendable {
    private let lock = NSLock()
    private var now: UInt64 = 1_000_000_000_000
    var time: UInt64 { lock.withLock { now } }
    func advance(_ milliseconds: UInt64) { lock.withLock { now += milliseconds * 1_000_000 } }
}

/// Plays at exactly 48 kHz of the test's clock.
private final class Speakers: PlayoutSink {
    let route: AudioOutputRoute? = AudioOutputRoute(
        epoch: 1, sampleRate: 48_000, deviceBufferFrames: 256, deviceLatencyFrames: nil)
    private(set) var bufferedFrames = 0
    let underflowEvents: UInt64 = 0
    private var isPlaying = false
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        bufferedFrames += samples.count / 2
        return .written
    }
    func beginPlayout(epoch: UInt64) -> Bool {
        isPlaying = true
        return true
    }
    func endPlayout(epoch: UInt64) { isPlaying = false }
    func pass(milliseconds: UInt64) {
        if isPlaying { bufferedFrames = max(0, bufferedFrames - Int(milliseconds) * 48) }
    }
}

/// Two ends on loopback, driven step by step on one thread with a clock of their own.
private final class Link {
    let clock = Clock()
    let sockets: [UDPSocket]
    let ends: [MemberMedia]  // The opener first.
    let speakers = [Speakers(), Speakers()]
    let mixers: [PlayoutMixer]
    var losesPackets = false
    var events: [[MemberMedia.Event]] = [[], []]

    init(timing: MemberMedia.Timing = .init()) throws {
        let sockets = try [0, 0].map { try UDPSocket(port: $0, timeoutMilliseconds: 1) }
        self.sockets = sockets
        let clock = clock
        let mixers = speakers.map { PlayoutMixer(output: $0) }
        self.mixers = mixers
        ends = try [0, 1].map {
            MemberMedia(
                socket: sockets[$0], mixer: mixers[$0], peerHost: "127.0.0.1",
                peerPort: try sockets[1 - $0].localPort(), sessionID: Data(0..<16), isOpener: $0 == 0,
                timing: timing, clock: { clock.time })
        }
    }

    static func epoch(_ number: UInt32) throws -> MediaEpoch {
        func keys(_ seed: UInt8) throws -> DirectionalKeys {
            try ProtocolCore.splitExporterOutput(Data((0..<64).map { seed &+ $0 &+ UInt8(number) }))
        }
        return try MediaEpoch(epoch: number, forward: keys(1), reverse: keys(101))
    }

    /// Lets time pass in steps, and delivers everything in between.
    func run(milliseconds: UInt64, step: UInt64 = 5, each: (UInt64) -> Void = { _ in }) {
        for _ in 0..<(milliseconds / step) {
            clock.advance(step)
            each(clock.time)
            for index in [0, 1] {
                #expect(ends[index].step(nil))
                while let received = sockets[index].receive() {
                    guard !losesPackets else { continue }
                    #expect(ends[index].step(ReceivedDatagram(received.datagram, host: received.host, port: received.port)))
                }
                mixers[index].service()
                speakers[index].pass(milliseconds: step)
                events[index] += ends[index].takeEvents()
            }
        }
    }

    func open(from sender: Int, kind: DeviceKind = .sound, id: UInt32 = 3) throws {
        ends[1 - sender].send(.receive(streamID: id, epoch: try Self.epoch(1), playoutTargetMilliseconds: 120))
        ends[sender].send(.transmit(streamID: id, kind: kind, epoch: try Self.epoch(1)))
    }

    func finish() -> [ReceiverMetrics] {
        run(milliseconds: 10)  // What was sent last still has to arrive.
        return ends.map {
            $0.requestExit()
            #expect(!$0.step(nil) && $0.failureDescription == nil)
            return $0.latestMetrics
        }
    }
}

private let block = Data(count: 960)

/// Sends a packet at each call, and counts them.
private final class Source {
    var sent: UInt64 = 0
    let id: UInt32
    init(id: UInt32 = 3) { self.id = id }
    func play(_ end: MemberMedia) {
        end.transmit(MicrophonePacket(timestamp: sent * 240, payload: block), on: id)
        sent += 1
    }
}

@Test(arguments: [0, 1]) func soundRunsEitherWayOnceThePathIsProved(sender: Int) throws {
    let link = try Link()
    let source = Source()
    try link.open(from: sender)
    link.ends[1 - sender].send(.start(streamID: 3, firstMediaTimestamp: 0))
    link.run(milliseconds: 20)
    #expect(link.events[sender] == [.pathReady(streamID: 3, keyEpoch: 1)])
    // Nothing leaves before the start.
    source.play(link.ends[sender])
    link.run(milliseconds: 5)
    source.sent = 0
    link.ends[sender].send(.start(streamID: 3, firstMediaTimestamp: nil))
    link.run(milliseconds: 1_000) { _ in source.play(link.ends[sender]) }
    let metrics = link.finish()
    #expect(metrics[1 - sender].audioPackets == 200)
    #expect(metrics[1 - sender].missingPackets == 0 && metrics[1 - sender].droppedDatagrams == 0)
    #expect(metrics[1 - sender].feedbackSent >= 1 && metrics[sender].droppedDatagrams == 0)
    #expect(metrics[1 - sender].challengesAnswered == 1)
}

@Test func provingThePathAgainIsNoLostPacket() throws {
    var timing = MemberMedia.Timing()
    timing.pathRefresh = 200_000_000
    let link = try Link(timing: timing)
    let source = Source()
    try link.open(from: 1)
    link.ends[0].send(.start(streamID: 3, firstMediaTimestamp: 0))
    link.run(milliseconds: 20)
    link.ends[1].send(.start(streamID: 3, firstMediaTimestamp: nil))
    link.run(milliseconds: 1_000) { _ in source.play(link.ends[1]) }
    let metrics = link.finish()
    #expect(metrics[0].challengesAnswered >= 4 && metrics[0].audioPackets == 200)
    #expect(metrics[0].missingPackets == 0)
}

@Test func newKeysTakeOverWithoutALostPacketHoweverSlowTheirProof() throws {
    var timing = MemberMedia.Timing()
    timing.rekeyAfter = 2_000_000_000
    let link = try Link(timing: timing)
    let source = Source()
    try link.open(from: 1)
    link.ends[0].send(.start(streamID: 3, firstMediaTimestamp: 0))
    link.ends[1].send(.start(streamID: 3, firstMediaTimestamp: nil))
    link.run(milliseconds: 20)
    link.run(milliseconds: 2_000) { _ in source.play(link.ends[1]) }
    #expect(link.events[1].contains(.rekeyDue(streamID: 3)))
    // The receiver has the new keys long before the sender: longer than the grace.
    link.ends[0].send(.install(streamID: 3, epoch: try Link.epoch(2)))
    link.run(milliseconds: 7_000) { _ in source.play(link.ends[1]) }
    link.ends[1].send(.install(streamID: 3, epoch: try Link.epoch(2)))
    link.run(milliseconds: 1_000) { _ in source.play(link.ends[1]) }
    #expect(link.events[1].contains(.pathReady(streamID: 3, keyEpoch: 2)))
    let metrics = link.finish()
    #expect(metrics[0].audioPackets == source.sent && metrics[0].droppedDatagrams == 0)
    #expect(metrics[1].droppedDatagrams == 0)  // No feedback under keys that are not in use.
}

@Test func aPathIsProvedAgainAndASilentOneStopsTheStream() throws {
    let link = try Link()
    let source = Source()
    try link.open(from: 1, kind: .sound)
    link.ends[0].send(.start(streamID: 3, firstMediaTimestamp: 0))
    link.ends[1].send(.start(streamID: 3, firstMediaTimestamp: nil))
    link.run(milliseconds: 65_000, step: 50) { _ in source.play(link.ends[1]) }
    #expect(link.events[1].filter { $0 == .pathReady(streamID: 3, keyEpoch: 1) }.count == 4)
    #expect(!link.events[1].contains(.pathLost(streamID: 3)))

    link.events = [[], []]
    link.losesPackets = true
    link.run(milliseconds: 31_000, step: 50) { _ in source.play(link.ends[1]) }
    #expect(link.events[1] == [.pathLost(streamID: 3)])
    let sent = link.ends[1].latestMetrics.microphonePacketsSent
    link.run(milliseconds: 1_000, step: 50) { _ in source.play(link.ends[1]) }
    #expect(link.finish()[1].microphonePacketsSent == sent)
}

@Test func aPathThatNeverAnswersIsGivenUpAfterThreeChallenges() throws {
    let link = try Link()
    link.ends[0].send(.transmit(streamID: 4, kind: .sound, epoch: try Link.epoch(1)))
    link.run(milliseconds: 4_900, step: 50)
    #expect(link.events[0].isEmpty)
    link.run(milliseconds: 200, step: 50)
    #expect(link.events[0] == [.pathLost(streamID: 4)])
    let metrics = link.finish()
    #expect(metrics[1].droppedDatagrams == 3)  // The other end knows no such stream.
}

@Test func severalStreamsOfASessionStayApart() throws {
    let link = try Link()
    let first = Source(id: 3), second = Source(id: 5)
    try link.open(from: 0, id: 3)
    try link.open(from: 1, id: 5)
    for id in [UInt32(3), 5] {
        for end in link.ends { end.send(.start(streamID: id, firstMediaTimestamp: 0)) }
    }
    link.run(milliseconds: 20)
    link.run(milliseconds: 500) { _ in
        first.play(link.ends[0])
        second.play(link.ends[1])
    }
    link.ends[0].send(.close(streamID: 3))
    link.ends[1].send(.close(streamID: 3))
    link.run(milliseconds: 500) { _ in
        first.play(link.ends[0])
        second.play(link.ends[1])
    }
    let metrics = link.finish()
    #expect(metrics[1].audioPackets == 100 && metrics[0].audioPackets == 200)
}
