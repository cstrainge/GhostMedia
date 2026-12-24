import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// Where everybody listens. The members get all addresses, also their own.
private final class Town: @unchecked Sendable {
    private let lock = NSLock()
    private var all: [MemberNetwork.Address] = []
    var addresses: [MemberNetwork.Address] { lock.withLock { all } }
    func add(_ port: UInt16) { lock.withLock { all.append(.init(host: "127.0.0.1", port: port)) } }
}

/// One computer, which can be started and stopped like the app.
private final class House: @unchecked Sendable {
    let identity: AppleOutputIdentity
    let groups: GroupHolder
    private let town: Town
    private let socket: UDPSocket
    private let hub: MediaHub
    private let lock = NSLock()
    private var log: [String] = []
    private var running = 0
    private var most = 0
    private var approvedDigests: [Data] = []
    var network: MemberNetwork?

    init(_ town: Town) throws {
        self.town = town
        identity = try .ephemeral()
        groups = try GroupHolder(store: GroupStore(store: ProbeStore()))
        socket = try UDPSocket(port: 0, timeoutMilliseconds: MediaHub.pollMilliseconds)
        hub = MediaHub(socket: socket, sink: SilentOutput())
    }
    deinit { network?.stop() }

    var key: Data { identity.publicKey }
    var notes: [String] { lock.withLock { log } }
    /// The most sessions that ran at once with one member. Counted by those that began.
    var mostAtOnce: Int { lock.withLock { most } }
    func approve(_ other: House) { lock.withLock { approvedDigests.append(other.identity.spkiDigest) } }

    func start(finds: Bool = true) throws {
        let made = try MemberNetwork(
            port: 0,
            configuration: .init(
                identity: identity, udpPort: socket.localPort(),
                start: { [identity, hub] _ in
                    MemberStreams(identity: identity, hub: hub, devices: MemberDevices())
                },
                find: { [town] in finds ? town.addresses : [] },
                approved: { [unowned self] in lock.withLock { approvedDigests } },
                admit: { [unowned self] key in
                    try change { $0.append(GroupMember(publicKey: key, label: "New")) }
                    return true
                },
                onBegin: { [unowned self] _ in
                    lock.withLock { running += 1; most = max(most, running); log.append("begin") }
                },
                onEnd: { [unowned self] _, why in lock.withLock { running -= 1; log.append("end \(why)") } },
                longestPause: .milliseconds(500)),
            groups: groups)
        network = made
        town.add(try made.port())
    }
    func stop() {
        network?.stop()
        network = nil
    }

    /// As the hub.
    func change(_ body: (inout [GroupMember]) -> Void) throws {
        let current = groups.current!.configuration
        var members = current.members
        body(&members)
        let next = try GroupConfiguration(
            groupID: current.groupID, term: current.term, revision: current.revision + 1,
            members: members)
        try groups.accept(SignedGroup(signing: next, by: identity), from: key, ownKey: key)
    }
}

private func found(_ houses: [House]) throws {
    let hub = houses[0]
    let group = try SignedGroup(
        signing: GroupConfiguration(
            groupID: Data(repeating: 5, count: 16), term: 1, revision: 1,
            members: houses.enumerated().map {
                GroupMember(publicKey: $1.key, role: $0 == 0 ? .hub : .member, label: "House \($0)")
            }), by: hub.identity)
    for house in houses { try house.groups.accept(group, from: hub.key, ownKey: house.key) }
}

private func eventually(_ seconds: Double = 8, _ condition: () -> Bool) -> Bool {
    let deadline = Date(timeIntervalSinceNow: seconds)
    while Date() < deadline {
        if condition() { return true }
        Thread.sleep(forTimeInterval: 0.01)
    }
    return condition()
}

private func areJoined(_ houses: [House]) -> Bool {
    houses.allSatisfy { house in
        house.network?.connected == Set(houses.map(\.key).filter { $0 != house.key })
    }
}

@Test func threeComputersThatStartTogetherKeepOneSessionForEachPair() throws {
    let town = Town()
    let houses = try (0..<3).map { _ in try House(town) }
    try found(houses)
    try houses.forEach { try $0.start() }
    #expect(eventually { areJoined(houses) }, "\(houses.map(\.notes))")
    // It stays that way.
    Thread.sleep(forTimeInterval: 1.5)
    let before = houses.map(\.notes)
    Thread.sleep(forTimeInterval: 1)
    #expect(areJoined(houses) && houses.map(\.notes) == before)
    #expect(houses.allSatisfy { $0.mostAtOnce == 2 }, "\(houses.map(\.notes))")

    // One leaves in good order and comes back as a new program.
    houses[2].stop()
    #expect(eventually { houses[0].network!.connected == [houses[1].key] })
    #expect(eventually { houses[0].notes.contains("end goodbye") })
    try houses[2].start()
    #expect(eventually { areJoined(houses) })

    // The hub removes one, and takes it back.
    try houses[0].change { $0.removeAll { $0.publicKey == houses[1].key } }
    #expect(eventually { houses[0].network!.connected == [houses[2].key] && houses[2].network!.connected == [houses[0].key] })
    #expect(eventually { houses[1].network!.connected.isEmpty })
    try houses[0].change { $0.append(GroupMember(publicKey: houses[1].key, label: "Back")) }
    #expect(eventually { areJoined(houses) }, "\(houses.map(\.notes))")
    houses.forEach { $0.stop() }
}

@Test func aNewConnectionFromARestartedComputerReplacesTheOldSession() throws {
    let town = Town()
    let houses = try (0..<2).map { _ in try House(town) }
    try found(houses)
    try houses[0].start(finds: false)
    try houses[1].start()
    #expect(eventually { areJoined(houses) })
    // The same computer again, as after a crash that the other end has not noticed yet.
    let twin = MemberNetwork.Address(host: "127.0.0.1", port: try houses[0].network!.port())
    let connection = try SecureConnection(
        connectingTo: twin.host, port: twin.port, identity: houses[1].identity,
        allowedSPKIDigests: [houses[0].identity.spkiDigest], timeoutMilliseconds: 2_000)
    let quiet = Quiet()
    let channel = try MemberChannel(
        connection,
        configuration: .init(
            ownKey: houses[1].key, peerKey: houses[0].key, isOpener: true, bootID: UUID(), udpPort: 50_000),
        groups: houses[1].groups, handler: quiet)
    let deadline = Date(timeIntervalSinceNow: 5)
    while !quiet.isUp, Date() < deadline { _ = try channel.work(waitingUpTo: 20) }
    #expect(eventually { houses[0].notes.prefix(3) == ["begin", "end duplicate", "begin"] }, "\(houses[0].notes)")
    #expect(houses[0].mostAtOnce == 1)
    houses.forEach { $0.stop() }
}

private final class Quiet: MemberHandler {
    var isUp = false
    func isReady() { isUp = true }
    func received(request: MemberMessage) throws {}
    func received(event: MemberMessage) {}
    func ended(_ streams: [MemberSession.Stream]) {}
    func groupChanged() {}
}

@Test func anApprovedComputerJoinsAndAStrangerDoesNot() throws {
    let town = Town()
    let hub = try House(town), new = try House(town), stranger = try House(town)
    try found([hub])
    try hub.start()
    // Each approved the hub, but the hub approved only one of them.
    new.approve(hub)
    stranger.approve(hub)
    try new.start()
    try stranger.start()
    Thread.sleep(forTimeInterval: 0.5)
    #expect(hub.network!.connected.isEmpty && new.groups.current == nil)
    hub.approve(new)
    #expect(eventually { new.groups.current?.configuration.members.count == 2 && areJoined([hub, new]) })
    // The hub has its real key now, not only the digest that its user compared.
    #expect(hub.groups.current?.configuration.position(ofPublicKey: new.key) != nil)
    #expect(stranger.groups.current == nil && stranger.network!.connected.isEmpty)
    [hub, new, stranger].forEach { $0.stop() }
}
