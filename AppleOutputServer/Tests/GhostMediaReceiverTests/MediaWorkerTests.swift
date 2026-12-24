import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

private let sessionID = [UInt8](0..<16)

/// Has no route, so packets stay in the jitter buffer and timing cannot affect tests.
private final class NoOutput: PlayoutSink {
    let route: AudioOutputRoute? = nil
    let bufferedFrames = 0
    let underflowEvents: UInt64 = 0
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult { .staleRoute }
    func beginPlayout(epoch: UInt64) -> Bool { false }
}

/// A Windows sender on loopback.
private final class Client {
    let socket: UDPSocket
    let worker: MediaWorker
    let hub: MediaHub
    let workerPort: UInt16

    init(
        clientIsPeer: Bool = true, onMicrophoneExpired: @escaping @Sendable () -> Void = {},
        clock: @escaping @Sendable () -> UInt64 = { DispatchTime.now().uptimeNanoseconds }
    ) throws {
        socket = try UDPSocket(port: 0, timeoutMilliseconds: 1_000)
        let receiving = try UDPSocket(port: 0, timeoutMilliseconds: MediaHub.pollMilliseconds)
        workerPort = try receiving.localPort()
        let port = try socket.localPort()
        worker = MediaWorker(
            socket: receiving, sink: NoOutput(), peerHost: "127.0.0.1",
            peerPort: clientIsPeer ? port : port &+ 1, sessionID: sessionID,
            onMicrophoneExpired: onMicrophoneExpired, clock: clock
        )
        hub = MediaHub(socket: receiving)
        hub.add(worker)
        worker.send(.play(true))
        worker.send(.open(streamID: 7, epoch: try Self.epoch(1), playoutTargetMilliseconds: 120))
    }

    static func epoch(_ number: UInt32) throws -> MediaEpoch {
        func keys(_ seed: UInt8) throws -> DirectionalKeys {
            try ProtocolCore.splitExporterOutput(Data((0..<64).map { seed &+ $0 &+ UInt8(number) }))
        }
        return try MediaEpoch(epoch: number, forward: keys(1), reverse: keys(101))
    }

    func send(
        _ kind: MediaKind, sequence: UInt64, timestamp: UInt64 = 0, epoch: UInt32 = 1,
        payload: Data = Data(count: 960), tamper: Bool = false, stream: UInt32 = 7
    ) throws {
        let keys = try Self.epoch(epoch).forward
        let header = MediaHeader(
            kind: kind, sessionID: sessionID, streamID: stream, direction: .windowsToApple,
            keyEpoch: epoch, sequence: sequence, mediaTimestamp: timestamp,
            payloadLength: UInt32(payload.count)
        )
        var datagram = try ProtectedMedia.seal(
            header: header, plaintext: payload, key: kind == .audio ? keys.mediaKey : keys.pathKey
        )
        if tamper { datagram[datagram.endIndex - 1] ^= 1 }
        #expect(socket.send(datagram, host: "127.0.0.1", port: workerPort))
    }

    func receive(epoch: UInt32 = 1) throws -> (header: MediaHeader, payload: Data) {
        let datagram = try #require(socket.receive()).datagram
        let header = try ProtocolCore.decodeMediaHeader(from: datagram)
        let keys = try Self.epoch(epoch).reverse
        let key = header.kind == .pathResponse ? keys.pathKey : keys.mediaKey
        return (header, try ProtectedMedia.open(datagram, header: header, key: key))
    }

    /// A challenge travels behind earlier datagrams, so its reply means they were handled.
    func sync(sequence: UInt64, epoch: UInt32 = 1) throws {
        let challenge = Data((0..<12).map { _ in UInt8.random(in: 0...255) })
        try send(.pathChallenge, sequence: sequence, epoch: epoch, payload: challenge)
        while true {
            let (header, payload) = try receive(epoch: epoch)
            guard header.kind == .pathResponse else { continue }
            #expect(payload == challenge)
            #expect(header.direction == .appleToWindows && header.mediaTimestamp == 0)
            return
        }
    }

    func challengeMicrophone(sequence: UInt64, epoch: UInt32 = 1) throws {
        try send(.pathChallenge, sequence: sequence, epoch: epoch, payload: Data(count: 12), stream: 8)
        let (header, _) = try receive(epoch: epoch)
        #expect(header.kind == .pathResponse && header.streamID == 8)
    }

    func finish() -> ReceiverMetrics {
        hub.remove(worker)
        #expect(worker.failureDescription == nil)
        return worker.latestMetrics
    }
}

@Test
func audioIsAcceptedOnlyAuthenticatedFreshAndAfterStart() throws {
    let client = try Client()
    let first: UInt64 = 48_000
    try client.send(.audio, sequence: 1, timestamp: first)  // Not started.
    try client.sync(sequence: 2)
    #expect(client.worker.answeredPathEpoch == 1)
    client.worker.send(.start(firstMediaTimestamp: first))
    try client.send(.audio, sequence: 3, timestamp: first)
    try client.send(.audio, sequence: 3, timestamp: first + 240)  // Replayed sequence.
    try client.send(.audio, sequence: 4, timestamp: first + 240, tamper: true)
    try client.send(.audio, sequence: 4, timestamp: first + 240)  // A forgery burns nothing.
    try client.send(.audio, sequence: 5, timestamp: first - 240)  // Before the start.
    try client.send(.audio, sequence: 6, timestamp: first + 480, payload: Data(count: 956))
    try client.sync(sequence: 7)
    let metrics = client.finish()
    #expect(metrics.audioPackets == 2)
    #expect(metrics.droppedDatagrams == 5)
    #expect(metrics.missingPackets == 0)
    #expect(metrics.challengesAnswered == 2)
}

@Test
func restartDropsAudioFromTheEarlierSegment() throws {
    let client = try Client()
    client.worker.send(.start(firstMediaTimestamp: 0))
    try client.send(.audio, sequence: 1, timestamp: 0)
    try client.sync(sequence: 2)
    client.worker.send(.stop)
    try client.send(.audio, sequence: 3, timestamp: 240)
    try client.sync(sequence: 4)
    client.worker.send(.start(firstMediaTimestamp: 48_000))
    try client.send(.audio, sequence: 5, timestamp: 480)
    try client.send(.audio, sequence: 6, timestamp: 48_000)
    try client.sync(sequence: 7)
    let metrics = client.finish()
    #expect(metrics.audioPackets == 2)
    #expect(metrics.droppedDatagrams == 2)
    #expect(metrics.playout?.jitter.bufferedFrames == 240)
}

@Test
func missingPacketsAreSequenceGapsNotReordering() throws {
    let client = try Client()
    client.worker.send(.start(firstMediaTimestamp: 0))
    for sequence: UInt64 in [100, 101, 105, 103] {
        try client.send(.audio, sequence: sequence, timestamp: (sequence - 100) * 240)
    }
    try client.sync(sequence: 106)
    #expect(client.finish().missingPackets == 2)  // 102 and 104; 103 was only delayed.
}

@Test
func audioArrivingWhileNoDeviceIsPlayingIsCountedAsEarly() throws {
    let client = try Client()  // Its output never opens.
    client.worker.send(.start(firstMediaTimestamp: 0))
    for index: UInt64 in 0..<140 {  // 0.7 s, about as long as opening the microphone takes.
        try client.send(.audio, sequence: index, timestamp: index * 240)
    }
    try client.sync(sequence: 140)
    let metrics = client.finish()
    let early = try #require(metrics.playout).jitter.earlyPackets
    #expect(early > 0 && metrics.audioPackets + early == 140)
    #expect(metrics.droppedDatagrams == early && metrics.missingPackets == 0)
}

@Test
func rekeyAcceptsBothEpochsWithoutFlushing() throws {
    let client = try Client()
    client.worker.send(.start(firstMediaTimestamp: 0))
    try client.send(.audio, sequence: 10, timestamp: 0)
    try client.sync(sequence: 11)
    client.worker.send(.rekey(try Client.epoch(2)))
    try client.sync(sequence: 1, epoch: 2)
    #expect(client.worker.answeredPathEpoch == 2)
    try client.send(.audio, sequence: 12, timestamp: 240)
    try client.send(.audio, sequence: 2, timestamp: 480, epoch: 2)
    try client.sync(sequence: 3, epoch: 2)
    let metrics = client.finish()
    #expect(metrics.audioPackets == 3)
    #expect(metrics.playout?.jitter.bufferedFrames == 720)
}

@Test
func closedStreamAndUnknownSourceGetNoReply() throws {
    let client = try Client()
    client.worker.send(.close)
    try client.send(.pathChallenge, sequence: 1, payload: Data(count: 12))
    let stranger = try Client(clientIsPeer: false)
    try stranger.send(.pathChallenge, sequence: 1, payload: Data(count: 12))
    #expect(client.socket.receive() == nil)
    #expect(stranger.socket.receive() == nil)
    #expect(client.finish().droppedDatagrams == 1)
    #expect(stranger.finish().droppedDatagrams == 1)
}

@Test
func feedbackHasTheSpecifiedLayoutAndCadence() throws {
    let client = try Client()
    client.worker.send(.start(firstMediaTimestamp: 0))
    let (header, payload) = try client.receive()
    let began = ContinuousClock.now
    let (second, _) = try client.receive()
    let interval = ContinuousClock.now - began
    #expect(header.kind == .feedback && second.kind == .feedback)
    #expect(second.sequence == header.sequence + 1)
    #expect(interval > .milliseconds(400) && interval < .milliseconds(700))
    #expect(payload.count == 32)
    #expect(Array(payload.prefix(8)) == [0, 0, 0, 7, 0, 0, 0, 1])
    #expect(payload.suffix(4).allSatisfy { $0 == 0 })  // No output route is running.
    #expect(client.finish().feedbackSent >= 2)
}

@Test
func tokenBucketBoundsSustainedRate() {
    var bucket = TokenBucket(ratePerSecond: 300, burst: 600)
    let accepted = (0..<10_000).count { bucket.take(nowNanoseconds: 1 + UInt64($0) * 1_000_000) }
    #expect((3_590...3_610).contains(accepted))
}

private func microphonePacket(_ timestamp: UInt64) -> MicrophonePacket {
    MicrophonePacket(timestamp: timestamp, payload: Data(repeating: 9, count: 480))
}

@Test
func microphoneSendsOnlyWhenStartedOnAnAuthorizedPath() throws {
    let client = try Client()
    client.worker.send(.openMicrophone(streamID: 8, epoch: try Client.epoch(1)))
    try client.challengeMicrophone(sequence: 1)
    #expect(client.worker.answeredMicrophonePathEpoch == 1)
    #expect(client.worker.answeredPathEpoch == nil)  // The speakers' path is separate.
    client.worker.sendMicrophone(microphonePacket(0))  // Not started.
    try client.challengeMicrophone(sequence: 2)
    client.worker.send(.startMicrophone)
    client.worker.sendMicrophone(microphonePacket(240))
    let (header, payload) = try client.receive()
    #expect(header.kind == .audio && header.direction == .appleToWindows)
    #expect(header.streamID == 8 && header.mediaTimestamp == 240)
    #expect(payload == Data(repeating: 9, count: 480))
    // Speaker audio does not belong on this stream, even with valid keys.
    try client.send(.audio, sequence: 3, stream: 8)
    try client.challengeMicrophone(sequence: 4)
    client.worker.send(.stopMicrophone)
    client.worker.sendMicrophone(microphonePacket(480))
    #expect(client.socket.receive() == nil)
    let metrics = client.finish()
    #expect(metrics.microphonePacketsSent == 1)
    #expect(metrics.droppedDatagrams == 1)
}

@Test
func microphoneMovesToNewKeysOnlyAfterTheirChallenge() throws {
    let client = try Client()
    client.worker.send(.openMicrophone(streamID: 8, epoch: try Client.epoch(1)))
    try client.challengeMicrophone(sequence: 1)
    client.worker.send(.startMicrophone)
    client.worker.send(.rekeyMicrophone(try Client.epoch(2)))
    client.worker.sendMicrophone(microphonePacket(0))
    #expect(try client.receive(epoch: 1).header.keyEpoch == 1)
    try client.challengeMicrophone(sequence: 1, epoch: 2)
    try client.challengeMicrophone(sequence: 2, epoch: 1)  // Late, and changes nothing.
    client.worker.sendMicrophone(microphonePacket(240))
    #expect(try client.receive(epoch: 2).header.keyEpoch == 2)
    #expect(client.finish().microphonePacketsSent == 2)
}

private final class TestClock: @unchecked Sendable {
    private let lock = NSLock()
    private var offset: UInt64 = 0
    private var expirations = 0
    func now() -> UInt64 { lock.withLock { DispatchTime.now().uptimeNanoseconds + offset } }
    func advance(_ nanoseconds: UInt64) { lock.withLock { offset += nanoseconds } }
    func expire() { lock.withLock { expirations += 1 } }
    var expired: Int { lock.withLock { expirations } }
}

@Test
func microphoneStopsWhenItsPathExpires() throws {
    let clock = TestClock()
    let client = try Client(onMicrophoneExpired: clock.expire, clock: clock.now)
    client.worker.send(.openMicrophone(streamID: 8, epoch: try Client.epoch(1)))
    try client.challengeMicrophone(sequence: 1)
    client.worker.send(.startMicrophone)
    clock.advance(MediaWorker.pathAuthorization)
    client.worker.sendMicrophone(microphonePacket(0))
    #expect(client.socket.receive() == nil)
    #expect(clock.expired == 1)
    // A new challenge alone does not resume capture; Windows must start again.
    try client.challengeMicrophone(sequence: 2)
    client.worker.sendMicrophone(microphonePacket(240))
    #expect(client.socket.receive() == nil)
    #expect(client.finish().microphonePacketsSent == 0)
}
