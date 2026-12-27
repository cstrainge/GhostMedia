import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// Runs the control connection against the other platform, with throwaway keys and a made-up
/// group. Both sides follow the same script: each fetches from the other, a stream is refused,
/// the member takes over as the hub, and the old hub closes. In a new group the member joins, so
/// it has to be the opener. The next run continues the group, with the roles exchanged.
///
///     GM_PROBE_IDENTITY=<folder>                       prints this computer's public key
///     GM_PROBE_PEER=<hex key> GM_PROBE_ROLE=hub|member
///     GM_PROBE_LISTEN=<port> or GM_PROBE_CONNECT=<ipv4:port>
///     GM_PROBE_NEW=1                                   forgets the group of earlier runs
///     swift test --filter probeAnotherComputer
private final class Probe: MemberHandler {
    static let devices = 9
    let isHub: Bool
    private let identity: AppleOutputIdentity
    private let peer: Data
    private let isOpener: Bool
    private let groups: GroupHolder
    /// What this end had before the run. A new group starts at 1.1.
    private let earlier: GroupVersion?
    private var channel: MemberChannel!
    private var found = [MemberDevice]()
    private var hasAsked = false
    private var hasOpened = false
    private var closesAt: ContinuousClock.Instant?
    private(set) var steps = [String]()

    init(
        _ identity: AppleOutputIdentity, peer: Data, isHub: Bool, isOpener: Bool, store: ProbeStore
    ) throws {
        (self.identity, self.peer, self.isHub, self.isOpener) = (identity, peer, isHub, isOpener)
        groups = try GroupHolder(store: GroupStore(store: store))
        earlier = groups.current?.version
        if isHub, earlier == nil {
            let first = GroupMember(publicKey: identity.publicKey, role: .hub, label: "Probe hub")
            try publish(GroupConfiguration(
                groupID: Data((0..<16).map { _ in UInt8.random(in: 1...255) }), term: 1, revision: 1, members: [first]))
        }
    }

    private func publish(_ next: GroupConfiguration) throws {
        try groups.accept(
            SignedGroup(signing: next, by: identity), from: identity.publicKey, ownKey: identity.publicKey)
        note("signed \(next.term).\(next.revision)")
    }

    private func note(_ step: String) {
        steps.append(step)
        print("probe \(isHub ? "hub" : "member"): \(step)")
        fflush(stdout)
    }

    func run(_ connection: SecureConnection) throws {
        guard connection.peerSPKIDigest == (try ProtocolCore.spkiDigest(forPublicKey: peer)) else {
            throw ReceiverError.removed
        }
        channel = try MemberChannel(
            connection,
            configuration: .init(
                ownKey: identity.publicKey, peerKey: peer, isOpener: isOpener, bootID: UUID(), udpPort: 51_848,
                admit: { [unowned self] key in
                    guard isHub, key == peer else { return false }
                    try publish(withPeer(isRouted: false))
                    return true
                }),
            groups: groups, handler: self)
        defer { channel = nil }
        let deadline = ContinuousClock.now + .seconds(30)
        while try channel.work(waitingUpTo: 50) {
            guard ContinuousClock.now < deadline else { throw ReceiverError.timedOut }
            try advance()
        }
        note("closed: \(channel.endReason)")
    }

    private func withPeer(isRouted: Bool) throws -> GroupConfiguration {
        let current = groups.current!.version
        var members = [
            GroupMember(publicKey: identity.publicKey, role: .hub, label: "Probe hub"),
            GroupMember(publicKey: peer, role: .backup, label: "Probe member"),
        ]
        // Enough of them that the configuration needs three blocks.
        members += (0..<60).map { number in
            GroupMember(
                publicKey: Data((0..<32).map { UInt8(truncatingIfNeeded: number &* 7 &+ $0 &+ 1) }),
                label: "Made up \(number)")
        }
        let sound = GroupRoute(kind: .sound, from: 0, to: 1, fromDevice: 11, toDevice: 22)
        return try GroupConfiguration(
            groupID: current.groupID, term: current.term, revision: current.revision + 1, members: members,
            routes: isRouted ? [sound] : [])
    }

    private func advance() throws {
        guard channel.isReady, channel.isInStep, let group = channel.group?.configuration else { return }
        if !hasAsked, group.members.count > 2 {
            hasAsked = true
            try askForDevices()
        }
        guard isHub else { return }
        if !group.routes.isEmpty, !hasOpened {
            hasOpened = true
            var open = MemberMessage.request(.streamOpen)
            (open.streamKind, open.fromDevice, open.toDevice, open.playoutTargetMilliseconds) = (.sound, 11, 22, 40)
            open.setAudioProfile(AudioProfile(
                codec: .pcmS16LE, sampleRateHz: 48_000, channels: 2, framesPerPacket: 240, channelLayout: .stereo,
                packetIntervalMicroseconds: 5_000, payloadBytes: 960))
            channel.request(open) { [unowned self] in
                note("open: \($0.form!) \($0.errorCode) retryable \($0.isRetryable)")
            }
        }
        if group.hub?.publicKey == peer {
            closesAt = closesAt ?? .now + .seconds(5)
            if .now >= closesAt! { try channel.close(reason: "probe done") }
        }
    }

    private func askForDevices() throws {
        var ask = MemberMessage.request(.deviceList)
        ask.after = found.last?.id ?? 0
        channel.request(ask) { [unowned self] answer in
            guard answer.form == .result else { return note("devices: \(answer.errorCode)") }
            found += answer.devices
            if answer.hasMoreDevices { return try askForDevices() }
            note("devices: \(found.count)")
            if isHub { try publish(withPeer(isRouted: true)) }
        }
    }

    // MARK: MemberHandler

    func isReady() {
        note("ready")
        if isHub, earlier != nil {
            do { try publish(withPeer(isRouted: false)) } catch { note("could not sign: \(error)") }
        }
    }
    func groupChanged() { note("group \(channel.group!.version.term).\(channel.group!.version.revision)") }
    func ended(_ streams: [MemberSession.Stream]) { note("lost \(streams.count)") }
    func received(event: MemberMessage) { note("event \(event.kind!)") }
    func received(request: MemberMessage) throws {
        switch request.kind {
        case .deviceList:
            let first: UInt64 = isHub ? 11 : 21
            let all = (0..<UInt64(Self.devices)).map {
                MemberDevice(id: first + $0, kind: .sound, part: isHub ? .provides : .uses, state: .ready, label: "Made up \($0)")
            }
            var answer = MemberMessage.result(.deviceList)
            try answer.setDevices(from: .init(name: "Mac", devices: all, input: .missing, clipboard: .missing), after: request.after)
            try channel.answer(answer)
        case .streamOpen:
            note("asked for \(request.streamKind!) \(request.fromDevice) to \(request.toDevice)")
            try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
            try publish(GroupConfiguration(
                groupID: groups.current!.version.groupID, term: groups.current!.version.term + 1, revision: 1,
                members: [
                    GroupMember(publicKey: identity.publicKey, role: .hub, label: "Probe member"),
                    GroupMember(publicKey: peer, label: "Probe hub"),
                ]))
        default: try channel.refuse("STATE_CONFLICT")
        }
    }

    /// Whether everything happened, whatever order the two ends' steps came in.
    func check() {
        let term = earlier?.term ?? 1, before = earlier?.revision ?? 1
        let first = "\(term).\(before + 1)", routed = "\(term).\(before + 2)", last = "\(term + 1).1"
        var expected = ["ready", "devices: 9", "group \(routed)", "group \(last)", "closed: probe done"]
        if isHub {
            // A new member is added before the hello is answered, so this end tells nobody.
            expected += [earlier == nil ? "signed 1.1" : "group \(first)", "signed \(first)", "signed \(routed)"]
            expected.append("open: error DEVICE_UNAVAILABLE retryable true")
        } else {
            expected += ["group \(first)", "asked for sound 11 to 22", "signed \(last)"]
        }
        #expect(Set(steps) == Set(expected), "\(steps)")
    }
}

/// Keeps values in a folder that only its owner can read, or in memory without one.
final class ProbeStore: SecureValueStore, @unchecked Sendable {
    private let lock = NSLock()
    private var values = [String: Data]()
    private let folder: URL?
    init(folder: URL? = nil) throws {
        self.folder = folder
        if let folder {
            try FileManager.default.createDirectory(
                at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        }
    }
    func data(for key: String) throws -> Data? {
        guard let folder else { return lock.withLock { values[key] } }
        return try? Data(contentsOf: folder.appending(path: key))
    }
    func set(_ data: Data, for key: String) throws {
        guard let folder else { return lock.withLock { values[key] = data } }
        try data.write(to: folder.appending(path: key), options: .atomic)
        try FileManager.default.setAttributes(
            [.posixPermissions: 0o600], ofItemAtPath: folder.appending(path: key).path)
    }
}

private func listen(
    on port: UInt16, _ identity: AppleOutputIdentity, for peer: Data
) throws -> (acceptor: ConnectionAcceptor, port: UInt16) {
    let listener = try TCPSocket.listen(port: port, timeoutMilliseconds: 6_000)
    let digest = try ProtocolCore.spkiDigest(forPublicKey: peer)
    let acceptor = ConnectionAcceptor(
        listener: listener, identity: identity, allowedSPKIDigests: { [digest] }, timeoutMilliseconds: 6_000)
    return (acceptor, try listener.localPort())
}

private func connect(
    to host: String, _ port: UInt16, _ identity: AppleOutputIdentity, peer: Data
) throws -> SecureConnection {
    try SecureConnection(
        connectingTo: host, port: port, identity: identity,
        allowedSPKIDigests: [ProtocolCore.spkiDigest(forPublicKey: peer)], timeoutMilliseconds: 6_000)
}

private final class Finished: @unchecked Sendable {
    let done = DispatchSemaphore(value: 0)
    var result: Result<Probe, any Error>?
}

@Test func theProbeWorksAgainstItself() throws {
    let first = (try AppleOutputIdentity.ephemeral(), try ProbeStore())
    let second = (try AppleOutputIdentity.ephemeral(), try ProbeStore())
    // The member joins. Then the group goes on, and the hub is the one that connects.
    for (listener, hubListens) in [(first, true), (first, false)] {
        let (own, ownStore) = listener, (other, otherStore) = second
        let (acceptor, port) = try listen(on: 0, own, for: other.publicKey)
        defer { acceptor.cancel() }
        let finished = Finished()
        Thread {
            finished.result = Result {
                let probe = try Probe(
                    other, peer: own.publicKey, isHub: !hubListens, isOpener: true, store: otherStore)
                try probe.run(connect(to: "127.0.0.1", port, other, peer: own.publicKey))
                return probe
            }
            finished.done.signal()
        }.start()
        let probe = try Probe(own, peer: other.publicKey, isHub: hubListens, isOpener: false, store: ownStore)
        try probe.run(#require(acceptor.nextSession(waitingUpTo: .seconds(5))))
        probe.check()
        finished.done.wait()
        try finished.result!.get().check()
    }
}

private let environment = ProcessInfo.processInfo.environment

@Test(.enabled(if: environment["GM_PROBE_IDENTITY"] != nil)) func probeAnotherComputer() throws {
    let folder = URL(filePath: environment["GM_PROBE_IDENTITY"]!)
    let store = try ProbeStore(folder: folder)
    let identity = try AppleIdentityManager(store: store).loadOrCreate()
    print("probe key: \(identity.publicKey.map { String(format: "%02x", $0) }.joined())")
    guard let text = environment["GM_PROBE_PEER"] else { return }
    let digits = Array(text)
    let peer = Data(stride(from: 0, to: digits.count - 1, by: 2).compactMap { UInt8(String(digits[$0...$0 + 1]), radix: 16) })
    try #require(peer.count == 32 && digits.count == 64)
    if environment["GM_PROBE_NEW"] != nil { try GroupStore(store: store).forget() }
    let isHub = environment["GM_PROBE_ROLE"] == "hub"
    let connection: SecureConnection, isOpener: Bool
    var acceptor: ConnectionAcceptor?
    defer { acceptor?.cancel() }
    if let port = environment["GM_PROBE_LISTEN"].flatMap(UInt16.init) {
        let waiting = try listen(on: port, identity, for: peer).acceptor
        acceptor = waiting
        print("probe: listening on \(port)")
        fflush(stdout)
        connection = try #require(waiting.nextSession(waitingUpTo: .seconds(300)))
        isOpener = false
    } else {
        let parts = try #require(environment["GM_PROBE_CONNECT"]).split(separator: ":")
        let port = try #require(UInt16(parts[1]))
        let deadline = ContinuousClock.now + .seconds(60)
        var opened: SecureConnection?
        while opened == nil {
            do { opened = try connect(to: String(parts[0]), port, identity, peer: peer) } catch {
                guard ContinuousClock.now < deadline else { throw error }
                Thread.sleep(forTimeInterval: 1)
            }
        }
        connection = opened!
        isOpener = true
    }
    let probe = try Probe(identity, peer: peer, isHub: isHub, isOpener: isOpener, store: store)
    try probe.run(connection)
    probe.check()
}
