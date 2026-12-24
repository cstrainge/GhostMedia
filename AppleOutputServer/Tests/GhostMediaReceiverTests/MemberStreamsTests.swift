import Foundation
import CoreGraphics
import GhostMediaClipboard
@testable import GhostMediaInput
import GhostMediaAppleSecurity
@testable import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaVideo
import Testing

@testable import GhostMediaReceiver

private final class MemoryStore: SecureValueStore, @unchecked Sendable {
    private let lock = NSLock()
    private var values = [String: Data]()
    func data(for key: String) throws -> Data? { lock.withLock { values[key] } }
    func set(_ data: Data, for key: String) throws { lock.withLock { values[key] = data } }
}

/// Plays into nothing at the real 48 kHz. Used on the hub's thread only.
private final class SilentSpeakers: PlayoutSink, @unchecked Sendable {
    let route: AudioOutputRoute? = AudioOutputRoute(
        epoch: 1, sampleRate: 48_000, deviceBufferFrames: 256, deviceLatencyFrames: nil)
    let underflowEvents: UInt64 = 0
    private var written = 0
    private var began: UInt64?
    var bufferedFrames: Int {
        guard let began else { return written }
        return max(0, written - Int((DispatchTime.now().uptimeNanoseconds - began) * 48 / 1_000_000))
    }
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        written += samples.count / 2
        return .written
    }
    func beginPlayout(epoch: UInt64) -> Bool {
        if began == nil { began = DispatchTime.now().uptimeNanoseconds }
        return true
    }
    func endPlayout(epoch: UInt64) { (began, written) = (nil, 0) }
}

/// A microphone that hears nothing, whose permission the test can take away.
private final class QuietMicrophone: MicrophoneSource, @unchecked Sendable {
    private let lock = NSLock()
    private var running = Set<Data>()
    private var permitted = true
    private var tones = [Data: Tone]()
    let grantCount = 0
    var isPermitted: Bool { lock.withLock { permitted } }
    var isInUse: Bool { lock.withLock { !running.isEmpty } }
    func isRunning(for sessionID: Data) -> Bool { lock.withLock { running.contains(sessionID) } }
    func start(for sessionID: Data, deliver: @escaping @Sendable (MicrophonePacket) -> Void) throws -> UInt64 {
        lock.withLock {
            guard running.insert(sessionID).inserted else { return }
            tones[sessionID] = Tone(from: 480, bytes: 480, deliver)
        }
        return 480
    }
    func stop(for sessionID: Data) {
        lock.withLock {
            running.remove(sessionID)
            return tones.removeValue(forKey: sessionID)
        }?.stop()
    }
    func stop() { lock.withLock { running = [] } }
    func withdraw() { lock.withLock { (permitted, running) = (false, []) } }
}

/// Sends a packet of silence every 5 ms while a stream wants it.
private final class Tone: @unchecked Sendable {
    private let lock = NSLock()
    private var count: UInt64 = 0
    private var isEnding = false
    private let done = DispatchSemaphore(value: 0)
    var sent: UInt64 { lock.withLock { count } }

    init(from first: UInt64 = 0, bytes: Int = 960, _ deliver: @escaping @Sendable (MicrophonePacket) -> Void) {
        Thread { [self] in
            let began = DispatchTime.now().uptimeNanoseconds
            while !lock.withLock({ isEnding }) {
                let due = (DispatchTime.now().uptimeNanoseconds - began) / 5_000_000
                while sent < due {
                    deliver(MicrophonePacket(timestamp: first + sent * 240, payload: Data(count: bytes)))
                    lock.withLock { count += 1 }
                }
                Thread.sleep(forTimeInterval: 0.002)
            }
            done.signal()
        }.start()
    }
    func stop() {
        lock.withLock { isEnding = true }
        done.wait()
    }
}

/// One computer with one session, on a thread of its own.
private final class Station: @unchecked Sendable {
    let identity: AppleOutputIdentity
    let groups: GroupHolder
    let microphone = QuietMicrophone()
    // Set these before the session.
    var camera: LiveCamera?
    var clipboard: LiveClipboard?
    var input: LiveInput?
    var port: UInt16 = 0  // Where the acceptor listens.
    var acceptor: ConnectionAcceptor?
    /// Gets the first bytes of a video connection to this computer.
    var onVideo: @Sendable (SecureConnection) -> Void = { _ in }
    private var devices: [MemberDevice]  // Guarded by lock.
    func change(_ body: (inout [MemberDevice]) -> Void) { lock.withLock { body(&devices) } }
    private let socket: UDPSocket
    private let hub: MediaHub
    private let lock = NSLock()
    private var log = [String]()
    private var jobs: [(MemberStreams, MemberChannel) throws -> Void] = []
    private var result = ReceiverMetrics()
    private let done = DispatchSemaphore(value: 0)

    init(devices: [MemberDevice], identity: AppleOutputIdentity? = nil, udpPort: UInt16 = 0) throws {
        self.identity = try identity ?? .ephemeral()
        self.devices = devices
        groups = try GroupHolder(store: GroupStore(store: MemoryStore()))
        socket = try UDPSocket(port: udpPort, timeoutMilliseconds: MediaHub.pollMilliseconds)
        hub = MediaHub(socket: socket, sink: SilentSpeakers())
    }

    func serve(
        _ connection: SecureConnection, peer: Data, isOpener: Bool, timing: MemberMedia.Timing
    ) {
        let started = Handover(connection)
        let (host, port, identity) = (connection.host, port, identity)
        let dial: @Sendable () throws -> SecureConnection = {
            try SecureConnection(
                connectingTo: host, port: port, identity: identity,
                allowedSPKIDigests: [ProtocolCore.spkiDigest(forPublicKey: peer)], timeoutMilliseconds: 2_000)
        }
        let devices = MemberDevices(
            list: { [unowned self] in lock.withLock { self.devices } }, microphone: microphone, camera: camera, clipboard: clipboard,
            input: input, dial: isOpener ? dial : nil)
        Thread { [self] in
            do {
                let streams = MemberStreams(
                    identity: identity, hub: hub,
                    devices: devices,
                    mediaTiming: timing, onEvent: { [unowned self] in note("\($0)") })
                let channel = try MemberChannel(
                    started.connection,
                    configuration: .init(
                        ownKey: identity.publicKey, peerKey: peer, isOpener: isOpener,
                        bootID: UUID(), udpPort: socket.localPort()),
                    groups: groups, handler: streams)
                let why = try streams.run(channel) { channel in
                    if let media = streams.media { lock.withLock { result = media.latestMetrics } }
                    for job in lock.withLock({ defer { jobs = [] }; return jobs }) { try job(streams, channel) }
                }
                note("end \(why)")
            } catch { note("failed \(error)") }
            acceptor?.cancel()
            done.signal()
        }.start()
    }

    var metrics: ReceiverMetrics { lock.withLock { result } }
    var notes: [String] { lock.withLock { log } }
    func note(_ line: String) { lock.withLock { log.append(line) } }
    func run(_ job: @escaping (MemberStreams, MemberChannel) throws -> Void) { lock.withLock { jobs.append(job) } }
    func finish() { done.wait() }
    func waits(for line: String) -> Bool {
        let deadline = ContinuousClock.now + .seconds(5)
        while ContinuousClock.now < deadline {
            if notes.contains(where: { $0.hasPrefix(line) }) { return true }
            Thread.sleep(forTimeInterval: 0.01)
        }
        Issue.record("no \"\(line)\" in \(notes)")
        return false
    }

    /// Runs something on the session's thread and waits for what it returns.
    func ask<Value>(_ body: @escaping (MemberStreams) -> Value) -> Value {
        let answer = Answer<Value>()
        run { streams, _ in
            answer.value = body(streams)
            answer.done.signal()
        }
        answer.done.wait()
        return answer.value!
    }
}

private final class Answer<Value>: @unchecked Sendable {
    var value: Value?
    let done = DispatchSemaphore(value: 0)
}

/// Hands a connection to the only thread that uses it from then on.
private final class Handover: @unchecked Sendable {
    let connection: SecureConnection
    init(_ connection: SecureConnection) { self.connection = connection }
}

private func group(_ first: Station, _ second: Station, revision: UInt32 = 1, routes: [GroupRoute]) throws -> SignedGroup {
    try SignedGroup(
        signing: GroupConfiguration(
            groupID: Data(repeating: 9, count: 16), term: 1, revision: revision,
            members: [
                GroupMember(publicKey: first.identity.publicKey, role: .hub, label: "First"),
                GroupMember(publicKey: second.identity.publicKey, label: "Second"),
            ], routes: routes), by: first.identity)
}

/// The first computer connects to the second.
private func pair(
    timing: MemberMedia.Timing = .init(), prepare: (Station, Station) throws -> Void = { _, _ in }
) throws -> (Station, Station) {
    let first = try Station(devices: [
        .init(id: 11, kind: .sound, part: .provides, state: .ready, label: "Sound"),
        .init(id: 12, kind: .sound, part: .uses, state: .ready, label: "Speakers"),
        .init(id: 13, kind: .microphone, part: .uses, state: .ready, label: "Virtual microphone"),
        .init(id: 14, kind: .camera, part: .uses, state: .ready, label: "Virtual camera"),
        .init(id: 15, kind: .camera, part: .provides, state: .ready, label: "Camera"),
    ])
    let second = try Station(devices: [
        .init(id: 22, kind: .sound, part: .uses, state: .ready, label: "Speakers"),
        .init(id: 23, kind: .sound, part: .provides, state: .ready, label: "Sound"),
        .init(id: 24, kind: .microphone, part: .provides, state: .ready, label: "Microphone"),
        .init(id: 25, kind: .camera, part: .provides, state: .ready, label: "Camera"),
        .init(id: 26, kind: .camera, part: .uses, state: .ready, label: "Virtual camera"),
    ])
    let signed = try group(first, second, routes: [
        GroupRoute(kind: .sound, from: 0, to: 1, fromDevice: 11, toDevice: 22),
        GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 23, toDevice: 12),
        GroupRoute(kind: .microphone, from: 1, to: 0, fromDevice: 24, toDevice: 13),
        GroupRoute(kind: .camera, from: 1, to: 0, fromDevice: 25, toDevice: 14),
        GroupRoute(kind: .camera, from: 0, to: 1, fromDevice: 15, toDevice: 26),
        GroupRoute(kind: .input, from: 0, to: 1),
        GroupRoute(kind: .input, from: 1, to: 0),
        GroupRoute(kind: .clipboard, from: 0, to: GroupRoute.nobody),
        GroupRoute(kind: .clipboard, from: 1, to: GroupRoute.nobody),
    ])
    for station in [first, second] {
        try station.groups.accept(signed, from: first.identity.publicKey, ownKey: station.identity.publicKey)
    }
    let listener = try TCPSocket.listen(port: 0, timeoutMilliseconds: 2_000)
    let port = try listener.localPort()
    (first.port, second.port) = (port, port)
    try prepare(first, second)
    let allowed = first.identity.spkiDigest
    let waiting = ConnectionAcceptor(
        listener: listener, identity: second.identity, allowedSPKIDigests: { [allowed] }, timeoutMilliseconds: 2_000,
        onVideo: second.onVideo, onInput: { [input = second.input] in input?.attach($0) },
        onClipboard: { [clipboard = second.clipboard] in clipboard?.attach($0) })
    second.acceptor = waiting
    Thread {
        do {
            let connection = try SecureConnection(
                connectingTo: "127.0.0.1", port: port, identity: first.identity,
                allowedSPKIDigests: [second.identity.spkiDigest], timeoutMilliseconds: 2_000)
            first.serve(connection, peer: second.identity.publicKey, isOpener: true, timing: timing)
        } catch { Issue.record(error) }
    }.start()
    second.serve(
        try #require(waiting.nextSession(waitingUpTo: .seconds(3))), peer: first.identity.publicKey, isOpener: false, timing: timing)
    #expect(first.waits(for: "ready") && second.waits(for: "ready"))
    return (first, second)
}

@Test func soundRunsBothWaysAtOnceThroughNewKeys() throws {
    var timing = MemberMedia.Timing()
    timing.rekeyAfter = 700_000_000
    let (first, second) = try pair(timing: timing)
    first.run { streams, _ in
        streams.openSound(from: 11, to: 22, playoutTargetMilliseconds: 60, firstMediaTimestamp: 0)
    }
    second.run { streams, _ in
        streams.openSound(from: 23, to: 12, playoutTargetMilliseconds: 60, firstMediaTimestamp: 0)
    }
    // The opener's streams have odd numbers here, the acceptor's even ones.
    #expect(first.waits(for: "sending(streamID: 1") && second.waits(for: "sending(streamID: 2"))
    #expect(first.waits(for: "playing(streamID: 2)") && second.waits(for: "playing(streamID: 1)"))
    let tones = [(first, UInt32(1)), (second, 2)].map { station, id in
        let media = station.ask { $0.media! }
        return Tone { media.transmit($0, on: id) }
    }
    Thread.sleep(forTimeInterval: 2)
    tones.forEach { $0.stop() }
    Thread.sleep(forTimeInterval: 0.5)  // The counts are published five times a second.
    let epochs = Answer<[UInt32]>()
    first.run { _, channel in
        epochs.value = [1, 2].map { channel.stream($0)?.keyEpoch ?? 0 }
        epochs.done.signal()
    }
    epochs.done.wait()
    #expect(epochs.value!.allSatisfy { $0 >= 2 }, "\(epochs.value!)")
    for (station, tone) in [(first, tones[1]), (second, tones[0])] {
        let metrics = station.metrics
        #expect(metrics.audioPackets == tone.sent && tone.sent > 300, "\(metrics) of \(tone.sent)")
        #expect(metrics.missingPackets == 0 && metrics.droppedDatagrams == 0, "\(metrics)")
    }
    first.run { streams, _ in streams.closeStream(1) }
    #expect(second.waits(for: "silent(streamID: 1)"))
    // Without its route the other one ends too, at both ends.
    try first.groups.accept(
        group(first, second, revision: 2, routes: []), from: first.identity.publicKey, ownKey: first.identity.publicKey)
    #expect(first.waits(for: "silent(streamID: 2)") && second.waits(for: "stoppedSending(streamID: 2)"))
    second.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
    #expect(first.notes.last == "end test over" && second.notes.last == "end test over")
}

@Test func theMicrophoneRunsOnlyWhileItsStreamDoes() throws {
    let (first, second) = try pair()
    func open() {
        first.run { _, channel in
            var open = MemberMessage.request(.streamOpen)
            (open.streamKind, open.fromDevice, open.toDevice) = (.microphone, 24, 13)
            open.setAudioProfile(MemberStreams.microphoneProfile)
            open.playoutTargetMilliseconds = 60
            channel.request(open) { opened in
                guard opened.form == .result else { return first.note("refused \(opened.errorCode)") }
                first.note("opened \(opened.streamID)")
                var start = MemberMessage.request(.streamStart)
                start.streamID = opened.streamID
                channel.request(start) { first.note("began \(opened.streamID) at \($0.firstMediaTimestamp ?? 0)") }
            }
        }
    }
    open()
    #expect(first.waits(for: "began 1 at 480") && second.waits(for: "sending(streamID: 1"))
    #expect(second.microphone.isInUse)
    second.microphone.withdraw()
    #expect(second.waits(for: "stoppedSending(streamID: 1)"))
    #expect(!second.microphone.isInUse)
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
    #expect(first.notes.last == "end test over")
}

private func readFrame(_ video: SecureConnection) throws {
    let header = try video.read(count: 24)
    #expect(header.prefix(4) == Data("GMVF".utf8))
    _ = try video.read(count: header[8..<12].reduce(0) { $0 << 8 | Int($1) })
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<1_000 where !condition() { Thread.sleep(forTimeInterval: 0.005) }
    return condition()
}

/// The camera is on the computer that opened the session, or on the other one. Whoever has it,
/// the connection for the pictures comes from the opener.
@Test(.needsEncoder, arguments: [true, false]) func theCameraServesEitherEndOfASession(openerHasCamera: Bool) throws {
    let capture = SharedCamera(), camera = LiveCamera(capture: capture)
    camera.setPermitted(true)
    LiveCamera.warmUp
    let token = Data(repeating: 7, count: 32)
    let shown = Answer<Data>(), framed = DispatchSemaphore(value: 0), over = DispatchSemaphore(value: 0)
    let (first, second) = try pair { first, second in
        (openerHasCamera ? first : second).camera = camera
        second.onVideo = { connection in
            guard openerHasCamera else { return camera.attach(connection) }
            shown.value = try? connection.read(count: ProtocolCore.videoAttachLength)
            shown.done.signal()
            if (try? readFrame(connection)) != nil { framed.signal() }
            while (try? readFrame(connection)) != nil {}
            over.signal()
        }
    }
    let (user, owner) = openerHasCamera ? (second, first) : (first, second)
    let answer = Answer<(session: Data, stream: UInt32, token: Data?)>()
    user.run { _, channel in
        var open = MemberMessage.request(.streamOpen)
        (open.streamKind, open.fromDevice, open.toDevice) = openerHasCamera ? (.camera, 15, 26) : (.camera, 25, 14)
        open.videoProfile = MemberVideoProfile(width: 1_280, height: 720, framesPerSecond: 30)
        channel.request(open) { opened in
            guard opened.form == .result else { return user.note("refused \(opened.errorCode)") }
            var start = MemberMessage.request(.streamStart)
            start.streamID = opened.streamID
            if openerHasCamera { try start.setAttachToken(token) }
            channel.request(start) {
                answer.value = (channel.sessionID, opened.streamID, $0.attachToken)
                answer.done.signal()
            }
        }
    }
    try #require(answer.done.wait(timeout: .now() + 5) == .success, "\(user.notes) \(owner.notes)")
    let (session, stream, given) = answer.value!
    if openerHasCamera {
        try #require(shown.done.wait(timeout: .now() + 5) == .success)
        #expect(try ProtocolCore.parseVideoAttach(shown.value!)
            == VideoAttach(sessionID: session, streamID: stream, token: token))
        #expect(given == nil && framed.wait(timeout: .now() + 5) == .success)
    } else {
        let video = try SecureConnection(
            connectingTo: "127.0.0.1", port: second.port, identity: first.identity,
            allowedSPKIDigests: [second.identity.spkiDigest], timeoutMilliseconds: 2_000)
        try video.tls.sendAll(ProtocolCore.encode(
            VideoAttach(sessionID: session, streamID: stream, token: #require(given))))
        try readFrame(video)
    }
    #expect(eventually { capture.heights == [720] })
    // The owner takes the permission away, and the user hears of it.
    camera.setPermitted(false)
    #expect(owner.waits(for: "stoppedSending(streamID: \(stream))"))
    #expect(eventually { capture.heights == [720, 0] })
    if openerHasCamera { #expect(over.wait(timeout: .now() + 5) == .success) }
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
}

@Test func theClipboardIsSharedAndComesBackAfterALostConnection() throws {
    let boards = [SharedBoard(), SharedBoard()]
    let clipboards = boards.map { LiveClipboard(pasteboard: $0) }
    clipboards.forEach { $0.setPermitted(true) }
    let (first, second) = try pair { (first, second) in
        (first.clipboard, second.clipboard) = (clipboards[0], clipboards[1])
    }
    first.run { streams, _ in streams.openShared(.clipboard) }
    #expect(first.waits(for: "sending(streamID: 1") && second.waits(for: "sending(streamID: 1"))
    func crosses(_ text: String, from: Int) -> Bool {
        boards[from].copy(text)
        return eventually { boards[1 - from].read(.text) == Data(text.utf8) }
    }
    Thread.sleep(forTimeInterval: 0.5)  // Both first offers.
    #expect(crosses("from the opener", from: 0))
    #expect(crosses("from the other", from: 1))
    // Ends its connection, but not the stream. The opener starts it again after 2 seconds.
    clipboards[1].stop()
    let began = first.notes.count
    #expect(eventually { first.notes.count > began })
    Thread.sleep(forTimeInterval: 0.5)
    #expect(crosses("again", from: 0) && crosses("and back", from: 1))
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
    #expect(first.notes.last == "end test over" && second.notes.last == "end test over")
}

/// A Mac whose mouse is pushed by the test.
private struct MouseMac {
    let screen = SharedMac()
    let source = MacInputSource(pointer: SourcePointer(
        place: { .zero }, move: { _ in }, setHidden: { _ in }, blocker: { nil }, mustStop: { nil }))
    let input: LiveInput

    init() {
        input = LiveInput(injector: screen, environment: screen, source: source)
        input.isTapping = false
        input.setPermitted(true)
    }

    /// Moves at the edge of the screen that leads to the other computer.
    func push(_ counts: Int32 = 10) {
        guard let edge = input.desk?.place.edge else { return }
        let isRight = edge == .right
        let event = CGEvent(
            mouseEventSource: nil, mouseType: .mouseMoved,
            mouseCursorPosition: CGPoint(x: isRight ? 999.5 : 0, y: 400), mouseButton: .left)!
        event.setIntegerValueField(.mouseEventDeltaX, value: Int64(isRight ? counts : -counts))
        for isTaking in [false, true] { _ = source.handle(.mouseMoved, event, isTaking: isTaking) }
    }
}

/// Whichever computer opened the session, the mouse of each can control the other one, as long
/// as a route allows it.
@Test func theMouseCrossesBothWaysOnlyWhereARouteLeads() throws {
    let macs = [MouseMac(), MouseMac()]
    let (first, second) = try pair { (first, second) in
        (first.input, second.input) = (macs[0].input, macs[1].input)
    }
    first.run { streams, _ in streams.openShared(.input) }
    #expect(first.waits(for: "sending(streamID: 1") && second.waits(for: "sending(streamID: 1"))
    #expect(eventually { macs.allSatisfy { $0.input.isClientHere } })
    // The two agree on where they stand, although nobody has placed them.
    let edges = macs.map { $0.input.desk?.place.edge }
    #expect(Set(edges) == [.left, .right], "\(edges)")

    for (own, other) in [(macs[0], macs[1]), (macs[1], macs[0])] {
        #expect(eventually { own.push(); return other.input.status.isControlling })
        #expect(eventually { own.push(); return other.screen.moveCount > 3 })
        #expect(!own.input.status.isControlling)
        // The user of the other computer moves its own mouse, which takes control back there.
        own.source.release()
        #expect(eventually { !other.input.status.isControlling && !own.source.isActive })
        Thread.sleep(forTimeInterval: 0.6)  // The pointer has just come back.
    }

    // While the first controls the second, its route goes. The other way stays open.
    #expect(eventually { macs[0].push(); return macs[1].input.status.isControlling })
    let next = try group(first, second, revision: 2, routes: [GroupRoute(kind: .input, from: 1, to: 0)])
    try first.groups.accept(next, from: first.identity.publicKey, ownKey: first.identity.publicKey)
    #expect(eventually { !macs[1].input.status.isControlling && !macs[0].source.isActive })
    Thread.sleep(forTimeInterval: 0.6)
    for _ in 0..<50 { macs[0].push(); Thread.sleep(forTimeInterval: 0.01) }
    #expect(!macs[0].source.isActive && !macs[1].input.status.isControlling)
    #expect(eventually { macs[1].push(); return macs[0].input.status.isControlling })
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
    #expect(first.notes.last == "end test over" && second.notes.last == "end test over")
}

private let environment = ProcessInfo.processInfo.environment

/// Joins the made-up group of the other platform's probe, and runs sound both ways and a
/// microphone for as long as that keeps the session open. Nothing is played or recorded.
///
///     GM_PROBE_IDENTITY=<folder> GM_PROBE_PEER=<hex key> GM_PROBE_TONES=<ipv4:port>
@Test(.enabled(if: environment["GM_PROBE_TONES"] != nil)) func probeTonesWithAnotherComputer() throws {
    let store = try ProbeStore(folder: URL(filePath: #require(environment["GM_PROBE_IDENTITY"])))
    let identity = try AppleIdentityManager(store: store).loadOrCreate()
    let digits = Array(try #require(environment["GM_PROBE_PEER"]))
    let peer = Data(stride(from: 0, to: digits.count - 1, by: 2).compactMap { UInt8(String(digits[$0...$0 + 1]), radix: 16) })
    let address = environment["GM_PROBE_TONES"]!.split(separator: ":")
    let station = try Station(devices: [
        .init(id: 22, kind: .sound, part: .uses, state: .ready, label: "Speakers"),
        .init(id: 23, kind: .sound, part: .provides, state: .ready, label: "Sound"),
        .init(id: 24, kind: .microphone, part: .provides, state: .ready, label: "Microphone"),
    ], identity: identity, udpPort: 51_848)
    var timing = MemberMedia.Timing()
    timing.rekeyAfter = 20_000_000_000
    let connection = try SecureConnection(
        connectingTo: String(address[0]), port: #require(UInt16(address[1])), identity: identity,
        allowedSPKIDigests: [ProtocolCore.spkiDigest(forPublicKey: peer)], timeoutMilliseconds: 6_000)
    station.serve(connection, peer: peer, isOpener: true, timing: timing)

    let began = ContinuousClock.now
    var (seen, reported, tone) = (0, 0, Tone?.none)
    var openAt: ContinuousClock.Instant?
    while ContinuousClock.now < began + .seconds(120) {
        let notes = station.notes
        for note in notes[seen...] {
            print("probe \(ContinuousClock.now - began): \(note)")
            if note.hasPrefix("groupChanged"), openAt == nil { openAt = .now }
            if note.contains(".sound)"), let id = UInt32(note.drop { !$0.isNumber }.prefix { $0.isNumber }) {
                let media = station.ask { $0.media! }
                tone = Tone { media.transmit($0, on: id) }
            }
            if note.hasPrefix("refused") || (note.hasPrefix("stoppedSending") && tone != nil) {
                openAt = .now + .seconds(2)
            }
        }
        seen = notes.count
        if let last = notes.last, last.hasPrefix("end") || last.hasPrefix("failed") { break }
        if let time = openAt, .now >= time {
            openAt = .distantFuture
            station.run { streams, _ in
                streams.openSound(from: 23, to: 12, playoutTargetMilliseconds: 120, firstMediaTimestamp: 0)
            }
        }
        let tens = Int((ContinuousClock.now - began).components.seconds) / 10
        if tens > reported {
            reported = tens
            print("probe drops: \(station.ask { $0.media?.latestDrops ?? [] })")
            print("probe \(tens * 10) s: tone \(tone?.sent ?? 0), \(station.metrics)")
        }
        fflush(stdout)
        Thread.sleep(forTimeInterval: 0.05)
    }
    tone?.stop()
    let metrics = station.metrics
    print("probe total: tone \(tone?.sent ?? 0), \(metrics)")
    #expect(station.notes.last == "end probe done")
    #expect(metrics.audioPackets > 11_000 && metrics.missingPackets == 0 && metrics.droppedDatagrams == 0)
}

extension ContinuousClock.Instant {
    fileprivate static var distantFuture: Self { .now + .seconds(86_400) }
}

@Test func theOtherComputerHearsWhatIsStoppedHere() throws {
    let clipboard = LiveClipboard(pasteboard: SharedBoard())
    clipboard.setPermitted(true)
    let (first, second) = try pair { _, second in second.clipboard = clipboard }
    func read(_ round: Int) {
        first.run { [unowned first] _, channel in
            channel.request(.request(.deviceList)) { answer in
                first.note("\(round) clipboard \(answer.clipboardState!), input \(answer.inputState!)")
            }
        }
    }
    #expect(first.waits(for: "ready") && second.waits(for: "ready"))
    read(1)
    #expect(first.waits(for: "1 clipboard ready, input missing"))
    clipboard.setPermitted(false)
    #expect(first.waits(for: "devicesChanged"))
    read(2)
    #expect(first.waits(for: "2 clipboard stopped, input missing"))
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
}

@Test func theOtherComputerHearsWhenADeviceMayBeUsed() throws {
    let (first, second) = try pair { _, second in
        second.change { $0[2].state = .notPermitted }
    }
    func read(_ from: Station) {
        from.run { [unowned from] _, channel in
            channel.request(.request(.deviceList)) { answer in
                from.note("microphone \(answer.devices.first { $0.kind == .microphone }!.state)")
            }
        }
    }
    #expect(first.waits(for: "ready") && second.waits(for: "ready"))
    // Nobody has asked yet, so nobody is told.
    second.change { $0[3].state = .missing }
    Thread.sleep(forTimeInterval: 1.2)
    #expect(!first.notes.contains("devicesChanged"))
    read(first)
    #expect(first.waits(for: "microphone notPermitted"))
    second.change { $0[2].state = .ready }
    #expect(first.waits(for: "devicesChanged"))
    read(first)
    #expect(first.waits(for: "microphone ready"))
    #expect(first.notes.filter { $0 == "devicesChanged" }.count == 1)
    first.run { _, channel in try channel.close(reason: "test over") }
    first.finish()
    second.finish()
}
