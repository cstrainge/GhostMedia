import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge

/// Listens, connects to the members that have no session yet, and keeps one session with each,
/// docs/14 section 2. Safe to call from any thread.
final class MemberNetwork: @unchecked Sendable {
    struct Address: Hashable, Sendable {
        var host: String
        var port: UInt16
    }

    /// The session with one member, once it is ready.
    struct Link {
        let channel: MemberChannel
        /// Opens another connection to the same computer. Nil at the end that accepted the
        /// session.
        let dial: (@Sendable () throws -> SecureConnection)?
    }

    struct Configuration: Sendable {
        var identity: AppleOutputIdentity
        /// New whenever the app starts.
        var bootID = UUID()
        var udpPort: UInt16
        /// Makes what runs in a session. It lives until the session ends, and there is never
        /// more than one for a member. Runs on the session's thread, as does all of it.
        var start: @Sendable (Link) throws -> MemberStreams
        /// Runs after each round of messages.
        var poll: @Sendable (Link, MemberStreams) throws -> Void = { _, _ in }
        /// Where members may be. Only hints: this computer's own address may be among them.
        var find: @Sendable () -> [Address]
        /// The SPKI digests of computers outside the group that the user has just approved: that is
        /// what the compared codes hold. On a hub, the computers that may join. On a computer
        /// without a group, the hub that it joins.
        var approved: @Sendable () -> [Data] = { [] }
        /// On a hub: puts an approved computer, by its raw key, into the configuration.
        var admit: (@Sendable (Data) throws -> Bool)?
        var onVideo: @Sendable (SecureConnection) -> Void = { _ in }
        var onInput: @Sendable (SecureConnection) -> Void = { _ in }
        var onClipboard: @Sendable (SecureConnection) -> Void = { _ in }
        /// Tells when a session with a member has begun, or ended and why.
        var onBegin: @Sendable (Data) -> Void = { _ in }
        var onEnd: @Sendable (Data, String) -> Void = { _, _ in }
        var ioMilliseconds: UInt32 = 5_000
        var firstPause = Duration.milliseconds(250)
        var longestPause = Duration.seconds(10)
    }

    /// One connection, on a thread of its own from the hello to the end of its session.
    private final class Connection: MemberHandler, @unchecked Sendable {
        let peer: Data  // Its raw key.
        let isOpener: Bool
        unowned let network: MemberNetwork
        // This thread only.
        var channel: MemberChannel?
        var streams: MemberStreams?
        var link: Link?
        var isDuplicate = false
        var failure: (any Error)?
        // Guarded by the network's condition.
        var isRetired = false  // A newer connection takes the place.
        var bootID: UUID?
        var began = ContinuousClock.now  // When it took its place.

        init(_ network: MemberNetwork, peer: Data, isOpener: Bool) {
            (self.network, self.peer, self.isOpener) = (network, peer, isOpener)
        }

        func isReady() {
            guard let link, network.takePlace(self) else {
                isDuplicate = true
                return
            }
            do {
                let made = try network.configuration.start(link)
                made.begin(link.channel)
                streams = made
                made.isReady()
                network.configuration.onBegin(peer)
            } catch { failure = error }
        }
        func received(request: MemberMessage) throws {
            guard let streams else { try channel?.refuse("STATE_CONFLICT", isRetryable: true); return }
            try streams.received(request: request)
        }
        func received(event: MemberMessage) { streams?.received(event: event) }
        func ended(_ lost: [MemberSession.Stream]) { streams?.ended(lost) }
        func groupChanged() { streams?.groupChanged() }
    }

    /// How long an older session may take to end when a newer one takes its place.
    private static let handOver = 3.0
    private static let lasted = Duration.seconds(5)
    /// How long to wait for the answer to a goodbye.
    private static let goodbye = Duration.milliseconds(500)

    private let configuration: Configuration
    private let groups: GroupHolder
    private let ownKey: Data
    private let listener: TCPSocket
    private var acceptor: ConnectionAcceptor!
    private let condition = NSCondition()

    // Guarded by condition.
    private var isStopping = false
    private var looksNow = false
    private var places: [Data: Connection] = [:]  // The session with each member.
    private var threads = 0

    /// Binds the port, and starts to listen and to look for the others. 0 takes any port.
    init(port: UInt16, configuration: Configuration, groups: GroupHolder) throws {
        (self.configuration, self.groups) = (configuration, groups)
        ownKey = configuration.identity.publicKey
        listener = try TCPSocket.listen(port: port, timeoutMilliseconds: configuration.ioMilliseconds)
        acceptor = ConnectionAcceptor(
            listener: listener, identity: configuration.identity,
            allowedSPKIDigests: { [weak self] in
                // A computer without a group can only join, and it does that by connecting.
                guard let self, self.groups.current != nil else { return [] }
                return Array(self.known())
            },
            timeoutMilliseconds: configuration.ioMilliseconds, onVideo: configuration.onVideo,
            onInput: configuration.onInput, onClipboard: configuration.onClipboard)
        spawn("listen") { $0.listen() }
        spawn("connect") { $0.look() }
    }

    func port() throws -> UInt16 { try listener.localPort() }

    /// The members that have a session with this computer.
    var connected: Set<Data> { condition.withLock { Set(places.keys) } }

    /// Looks for members now instead of after the present pause, for example after pairing.
    func lookNow() {
        condition.withLock {
            looksNow = true
            condition.broadcast()
        }
    }

    /// Says goodbye to everyone, and returns when all is over, or after two seconds.
    func stop() {
        condition.withLock {
            isStopping = true
            condition.broadcast()
        }
        acceptor.cancel()
        let deadline = Date(timeIntervalSinceNow: 2)
        condition.withLock { while threads > 0, condition.wait(until: deadline) {} }
    }

    /// Each thread keeps this object until it ends.
    private func spawn(_ name: String, _ body: @escaping @Sendable (MemberNetwork) -> Void) {
        condition.withLock { threads += 1 }
        let thread = Thread { [self] in
            body(self)
            condition.withLock {
                threads -= 1
                condition.broadcast()
            }
        }
        thread.name = "GhostMedia \(name)"
        thread.start()
    }

    // MARK: Who may connect

    /// The SPKI digests of everybody who may have a session with this computer at the moment.
    private func known() -> Set<Data> {
        var known = Set(configuration.approved())
        if let group = groups.current?.configuration, group.position(ofPublicKey: ownKey) != nil {
            known.formUnion(group.members.compactMap { try? ProtocolCore.spkiDigest(forPublicKey: $0.publicKey) })
        }
        known.remove(configuration.identity.spkiDigest)
        return known
    }

    private func missing() -> Set<Data> {
        let all = known()
        let present = connected.compactMap { try? ProtocolCore.spkiDigest(forPublicKey: $0) }
        return all.subtracting(present)
    }

    private var hasStopped: Bool { condition.withLock { isStopping } }

    // MARK: Listening and connecting

    private func listen() {
        while !hasStopped {
            guard let connection = acceptor.nextSession(waitingUpTo: .seconds(1)) else { continue }
            // Which session stays is decided after the hello, so the next one need not wait.
            acceptor.finish(connection)
            guard known().contains(connection.peerSPKIDigest) else { continue }
            spawn("session") { $0.serve(connection, address: nil) }
        }
    }

    private func look() {
        var pause = configuration.firstPause
        var before = Set<Data>()
        while !hasStopped {
            let wanted = missing()
            // Somebody new to look for: start again with short pauses.
            if !wanted.isSubset(of: before) { pause = configuration.firstPause }
            before = wanted
            if !wanted.isEmpty {
                for address in configuration.find() where !hasStopped && !missing().isEmpty { open(address) }
            }
            let (seconds, attoseconds) = pause.components
            // Up to a quarter longer, so that two computers do not keep meeting.
            let wait = (Double(seconds) + Double(attoseconds) / 1e18) * Double.random(in: 1...1.25)
            if !wanted.isEmpty { pause = min(pause * 2, configuration.longestPause) }
            condition.withLock {
                let deadline = Date(timeIntervalSinceNow: wanted.isEmpty ? 0.5 : wait)
                while !isStopping, !looksNow, condition.wait(until: deadline) {}
                if looksNow { pause = configuration.firstPause }
                looksNow = false
            }
        }
    }

    /// Nobody can say who is at an address before the handshake.
    private func open(_ address: Address) {
        guard let connection = try? connect(to: address, allowing: Array(known())),
            // Otherwise there is a session with it already.
            missing().contains(connection.peerSPKIDigest)
        else { return }
        spawn("session") { $0.serve(connection, address: address) }
    }

    private func connect(to address: Address, allowing digests: [Data]) throws -> SecureConnection {
        try SecureConnection(
            connectingTo: address.host, port: address.port, identity: configuration.identity,
            allowedSPKIDigests: digests, timeoutMilliseconds: configuration.ioMilliseconds)
    }

    // MARK: One session

    private func serve(_ connection: SecureConnection, address: Address?) {
        guard let peer = try? connection.tls.peerPublicKey() else { return }
        let mine = Connection(self, peer: peer, isOpener: address != nil)
        var why = ""
        do {
            let channel = try MemberChannel(
                connection,
                configuration: .init(
                    ownKey: ownKey, peerKey: peer, isOpener: address != nil, bootID: configuration.bootID,
                    udpPort: configuration.udpPort,
                    admit: { [configuration, groups] key in
                        guard let admit = configuration.admit else { return false }
                        // A member that lost its copy of the group gets it again.
                        if groups.current?.configuration.position(ofPublicKey: key) == nil {
                            guard try configuration.approved().contains(ProtocolCore.spkiDigest(forPublicKey: key))
                            else { return false }
                        }
                        return try admit(key)
                    }),
                groups: groups, handler: mine)
            mine.channel = channel
            let digest = connection.peerSPKIDigest
            var dial: (@Sendable () throws -> SecureConnection)?
            if let address {
                dial = { [weak self] in
                    guard let self else { throw ReceiverError.cancelled }
                    return try self.connect(to: address, allowing: [digest])
                }
            }
            mine.link = Link(channel: channel, dial: dial)
            try work(channel, mine)
            why = channel.endReason
        } catch { why = "\(error)" }
        mine.streams?.finish()
        leavePlace(mine, why: why)
    }

    private func work(_ channel: MemberChannel, _ mine: Connection) throws {
        var leavesAt: ContinuousClock.Instant?
        while try channel.work(waitingUpTo: MemberStreams.pollMilliseconds) {
            if let failure = mine.failure { throw failure }
            if let time = leavesAt {
                guard .now < time else { return }
                continue
            }
            let (stops, isRetired) = condition.withLock { (isStopping, mine.isRetired) }
            guard !stops, !isRetired, !mine.isDuplicate else {
                // The devices are free before the goodbye, so that a new session need not wait.
                mine.streams?.finish()
                mine.streams = nil
                let reason = stops ? "goodbye" : "duplicate"
                leavePlace(mine, why: reason)
                try channel.close(reason: reason)
                leavesAt = .now + Self.goodbye
                continue
            }
            if let streams = mine.streams, let link = mine.link {
                try streams.advance()
                try configuration.poll(link, streams)
            }
        }
    }

    /// Whether this connection becomes the session with its member. Waits until the one that it
    /// replaces has let go of the devices.
    private func takePlace(_ new: Connection) -> Bool {
        condition.withLock {
            new.bootID = new.channel?.peerBootID
            guard !isStopping else { return false }
            if let old = places[new.peer] {
                guard MemberSession.newReplacesOld(
                    oldIsOpener: old.isOpener, newIsOpener: new.isOpener, isSameBoot: old.bootID == new.bootID,
                    ownKey: ownKey, peerKey: new.peer)
                else { return false }
                old.isRetired = true
                let deadline = Date(timeIntervalSinceNow: Self.handOver)
                while places[new.peer] != nil { guard condition.wait(until: deadline) else { return false } }
            }
            places[new.peer] = new
            new.began = .now
            return true
        }
    }

    private func leavePlace(_ mine: Connection, why: String) {
        let hadPlace = condition.withLock { () -> Bool in
            guard places[mine.peer] === mine else { return false }
            places[mine.peer] = nil
            // It may be back at once. But one that fails right away must not be tried without a pause.
            if !mine.isRetired, .now - mine.began > Self.lasted { looksNow = true }
            condition.broadcast()
            return true
        }
        if hadPlace { configuration.onEnd(mine.peer, why) }
    }
}
