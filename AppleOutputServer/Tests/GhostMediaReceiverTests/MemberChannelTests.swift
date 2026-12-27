import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

private final class MemoryStore: SecureValueStore, @unchecked Sendable {
    private let lock = NSLock()
    private var values = [String: Data]()
    func data(for key: String) throws -> Data? { lock.withLock { values[key] } }
    func set(_ data: Data, for key: String) throws { lock.withLock { values[key] = data } }
}

/// One computer, whose sessions each run on a thread of their own.
private final class Computer: @unchecked Sendable {
    let identity: AppleOutputIdentity
    let groups: GroupHolder
    let bootID = UUID()
    var admits: (@Sendable (Data) throws -> Bool)?

    init(_ identity: AppleOutputIdentity? = nil) throws {
        self.identity = try identity ?? .ephemeral()
        groups = try GroupHolder(store: GroupStore(store: MemoryStore()))
    }
    var key: Data { identity.publicKey }

    func knows(_ group: SignedGroup, from hub: Computer) throws {
        try groups.accept(group, from: hub.key, ownKey: key)
    }
}

/// Runs one end of a session and notes what happened.
private final class End: MemberHandler, @unchecked Sendable {
    private let lock = NSLock()
    private var log = [String]()
    private var jobs: [(MemberChannel) throws -> Void] = []
    private let done = DispatchSemaphore(value: 0)
    private var channel: MemberChannel!  // Used only by its thread once started.

    init(_ connection: SecureConnection, _ own: Computer, peer: Computer, isOpener: Bool, silence: Duration) throws {
        channel = try MemberChannel(
            connection,
            configuration: .init(
                ownKey: own.key, peerKey: peer.key, isOpener: isOpener, bootID: own.bootID, udpPort: 50_000,
                admit: own.admits, pingInterval: .milliseconds(100), silence: silence),
            groups: own.groups, handler: self)
    }

    func start() {
        Thread { [self] in
            var why = ""
            do {
                while try channel.work(waitingUpTo: 20) {
                    for job in lock.withLock({ defer { jobs = [] }; return jobs }) { try job(channel) }
                }
                why = channel.endReason
            } catch { why = "failed: \(error)" }
            note("end \(why)")
            channel = nil  // Closes the connection.
            done.signal()
        }.start()
    }

    func run(_ job: @escaping (MemberChannel) throws -> Void) { lock.withLock { jobs.append(job) } }
    func note(_ line: String) { lock.withLock { log.append(line) } }
    var notes: [String] { lock.withLock { log } }
    func waits(for line: String, _ limit: Duration = .seconds(5)) -> Bool {
        let deadline = ContinuousClock.now + limit
        while ContinuousClock.now < deadline {
            if notes.contains(where: { $0.hasPrefix(line) }) { return true }
            Thread.sleep(forTimeInterval: 0.01)
        }
        Issue.record("no \"\(line)\" in \(notes)")
        return false
    }
    func close() { run { try $0.close(reason: "test over") } }

    func isReady() { note("ready") }
    func groupChanged() { note("group \(channel.group!.version.term).\(channel.group!.version.revision)") }
    func ended(_ streams: [MemberSession.Stream]) { note("lost \(streams.map(\.id))") }
    func received(event: MemberMessage) { note("event \(event.kind!) \(event.streamID) \(event.reason)") }
    func received(request: MemberMessage) throws {
        note("asked \(request.kind!)")
        var result = MemberMessage.result(request.kind!)
        if request.kind == .deviceList { try result.setDevices(from: .init(name: "Mac", devices: [], input: .ready, clipboard: .ready), after: 0) }
        try channel.answer(result)
    }
}

private func connect(
    _ opener: Computer, _ acceptor: Computer, silence: Duration = .seconds(3)
) throws -> (opener: End, acceptor: End) {
    let listener = try TCPSocket.listen(port: 0, timeoutMilliseconds: 2_000)
    let port = try listener.localPort()
    let allowed = opener.identity.spkiDigest
    let waiting = ConnectionAcceptor(
        listener: listener, identity: acceptor.identity, allowedSPKIDigests: { [allowed] },
        timeoutMilliseconds: 2_000)
    defer { waiting.cancel() }
    let result = Opened()
    Thread {
        result.end = Result {
            let connection = try SecureConnection(
                connectingTo: "127.0.0.1", port: port, identity: opener.identity,
                allowedSPKIDigests: [acceptor.identity.spkiDigest], timeoutMilliseconds: 2_000)
            let end = try End(connection, opener, peer: acceptor, isOpener: true, silence: silence)
            end.start()
            return end
        }
        result.done.signal()
    }.start()
    // The acceptor starts to listen here, and hands over the connection with its first bytes.
    let into = try #require(waiting.nextSession(waitingUpTo: .seconds(3)))
    let second = try End(into, acceptor, peer: opener, isOpener: false, silence: silence)
    second.start()
    result.done.wait()
    return (try result.end!.get(), second)
}

private final class Opened: @unchecked Sendable {
    let done = DispatchSemaphore(value: 0)
    var end: Result<End, any Error>?
}

private func group(
    of hub: Computer, _ others: [Computer], backup: Computer? = nil, term: UInt32 = 1, revision: UInt32 = 1,
    sound: Bool = false
) throws -> SignedGroup {
    var members = [GroupMember(publicKey: hub.key, role: .hub, label: "Hub")]
    members += others.map { GroupMember(publicKey: $0.key, role: $0 === backup ? .backup : .member, label: "Member") }
    return try SignedGroup(
        signing: GroupConfiguration(
            groupID: Data(repeating: 3, count: 16), term: term, revision: revision, members: members,
            routes: sound ? [GroupRoute(kind: .sound, from: 0, to: 1, fromDevice: 5, toDevice: 6)] : []),
        by: hub.identity)
}

private func openSound(_ end: End) {
    end.run { channel in
        var open = MemberMessage.request(.streamOpen)
        (open.streamKind, open.fromDevice, open.toDevice, open.playoutTargetMilliseconds) = (.sound, 5, 6, 40)
        open.setAudioProfile(AudioProfile(
            codec: .pcmS16LE, sampleRateHz: 48_000, channels: 2, framesPerPacket: 240, channelLayout: .stereo,
            packetIntervalMicroseconds: 5_000, payloadBytes: 960))
        channel.request(open) { opened in
            guard opened.form == .result else { return end.note("refused \(opened.errorCode)") }
            end.note("open \(opened.streamID)")
            var start = MemberMessage.request(.streamStart)
            (start.streamID, start.firstMediaTimestamp) = (opened.streamID, 1)
            channel.request(start) { end.note("start \($0.form!)") }
        }
    }
}

@Test func bothEndsAskAndEitherMayCloseAMemberSession() throws {
    let hub = try Computer(), mac = try Computer()
    let first = try group(of: hub, [mac], sound: true)
    for computer in [hub, mac] { try computer.knows(first, from: hub) }
    for hubOpens in [true, false] {
        let ends = try hubOpens ? connect(hub, mac) : connect(mac, hub)
        let (atHub, atMac) = hubOpens ? (ends.opener, ends.acceptor) : (ends.acceptor, ends.opener)
        #expect(atHub.waits(for: "ready") && atMac.waits(for: "ready"))
        atMac.run { $0.request(.request(.deviceList)) { atMac.note("devices \($0.form!)") } }
        openSound(atHub)
        #expect(atMac.waits(for: "devices result") && atHub.waits(for: "start result"))
        #expect(atHub.notes.contains("open \(hubOpens ? 1 : 2)"))
        // The pings keep it alive for longer than the silence that would end it.
        Thread.sleep(forTimeInterval: 0.3)
        atMac.close()
        #expect(atMac.waits(for: "end test over") && atHub.waits(for: "end test over"))
    }
}

@Test func theOlderEndFetchesTheNewerConfigurationWhicheverEndItIs() throws {
    let hub = try Computer(), mac = try Computer()
    let first = try group(of: hub, [mac], sound: true)
    for hubOpens in [true, false] {
        let mac = try Computer(mac.identity), hub = try Computer(hub.identity)
        try mac.knows(first, from: hub)
        try hub.knows(first, from: hub)
        try hub.knows(group(of: hub, [mac], revision: 2, sound: true), from: hub)
        let ends = try hubOpens ? connect(hub, mac) : connect(mac, hub)
        let (atHub, atMac) = hubOpens ? (ends.opener, ends.acceptor) : (ends.acceptor, ends.opener)
        #expect(atMac.waits(for: "group 1.2"))
        openSound(atHub)
        #expect(atHub.waits(for: "start result"))
        // The owner takes the route away while it plays.
        try hub.knows(group(of: hub, [mac], revision: 3), from: hub)
        #expect(atMac.waits(for: "group 1.3") && atHub.waits(for: "lost ["))
        #expect(mac.groups.current == hub.groups.current)
        openSound(atHub)
        #expect(atHub.waits(for: "refused FORBIDDEN"))
        // And then the computer itself.
        try hub.knows(group(of: hub, [], revision: 4), from: hub)
        #expect(atMac.waits(for: "end removed") && atHub.waits(for: "end removed"))
        #expect(mac.groups.current?.version.revision == 3)
    }
}

@Test func aComputerJoinsOnlyAfterTheHubsUserApprovedIt() throws {
    let hub = try Computer(), mac = try Computer()
    try hub.knows(group(of: hub, []), from: hub)
    let refused = try connect(mac, hub)
    #expect(refused.acceptor.waits(for: "end failed") && refused.opener.waits(for: "end"))
    #expect(mac.groups.current == nil)

    let macKey = mac.key
    hub.admits = { [unowned hub, unowned mac] key in
        guard key == macKey else { return false }
        try hub.knows(group(of: hub, [mac], revision: 2), from: hub)
        return true
    }
    let ends = try connect(mac, hub)
    #expect(ends.opener.waits(for: "group 1.2"))
    #expect(mac.groups.current == hub.groups.current)
    ends.opener.close()
    #expect(ends.acceptor.waits(for: "end test over"))
}

@Test func aMemberThatMissedTwoTakeoversFollowsThem() throws {
    let a = try Computer(), b = try Computer(), c = try Computer(), away = try Computer()
    let first = try group(of: a, [b, c, away], backup: b)
    for computer in [a, b, c, away] { try computer.knows(first, from: a) }
    for next in try [
        group(of: b, [a, c, away], backup: c, term: 2), group(of: c, [a, b, away], term: 3, revision: 1),
    ] { try a.knows(next, from: b) }
    let ends = try connect(away, a)
    #expect(ends.opener.waits(for: "group 3.1"))
    #expect(ends.opener.notes.contains("group 2.1"))
    #expect(away.groups.current == a.groups.current)
    #expect(try away.groups.find(term: 1, revision: 0) == first)
    ends.opener.close()
    #expect(ends.opener.waits(for: "end test over"))
}

@Test func aStrangeHubIsRefusedAndBothEndsLearnWhy() throws {
    let hub = try Computer(), other = try Computer(), mac = try Computer()
    try mac.knows(group(of: hub, [mac, other]), from: hub)
    try other.knows(group(of: other, [mac, hub], term: 2), from: other)
    let ends = try connect(other, mac)
    #expect(ends.acceptor.waits(for: "end group_unknown_hub") && ends.opener.waits(for: "end group_unknown_hub"))
    #expect(mac.groups.current?.version.term == 1)
}

@Test func aQuietComputerEndsTheSession() throws {
    let hub = try Computer(), mac = try Computer()
    let first = try group(of: hub, [mac])
    for computer in [hub, mac] { try computer.knows(first, from: hub) }
    let ends = try connect(mac, hub, silence: .milliseconds(400))
    #expect(ends.acceptor.waits(for: "ready"))
    ends.opener.run { _ in Thread.sleep(forTimeInterval: 1) }
    #expect(ends.acceptor.waits(for: "end failed: the other computer has gone quiet"))
}

@Test func anAnswerThatComesAfterTheCloseIsNotHeard() throws {
    let hub = try Computer(), mac = try Computer()
    let first = try group(of: hub, [mac])
    for computer in [hub, mac] { try computer.knows(first, from: hub) }
    let ends = try connect(hub, mac)
    #expect(ends.opener.waits(for: "ready") && ends.acceptor.waits(for: "ready"))
    // Busy, so that the answer cannot come before the close.
    ends.acceptor.run { _ in Thread.sleep(forTimeInterval: 0.3) }
    Thread.sleep(forTimeInterval: 0.1)
    let opener = ends.opener
    opener.run { channel in
        channel.request(.request(.deviceList)) { _ in opener.note("late answer") }
        _ = try? channel.work(waitingUpTo: 0)  // Sends it.
        try? channel.close(reason: "test over")
    }
    #expect(opener.waits(for: "end test over") && ends.acceptor.waits(for: "end test over"))
    #expect(!opener.notes.contains("late answer"))
}
