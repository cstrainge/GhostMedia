import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// Where everybody listens.
private final class Street: @unchecked Sendable {
    private let lock = NSLock()
    private var all: [MemberNetwork.Address] = []
    var addresses: [MemberNetwork.Address] { lock.withLock { all } }
    func add(_ port: UInt16) { lock.withLock { all.append(.init(host: "127.0.0.1", port: port)) } }
}

private final class Home: @unchecked Sendable {
    let identity: AppleOutputIdentity
    let groups: GroupHolder
    let street: Street
    private let lock = NSLock()
    private var approved: [Data: String] = [:]
    let melody = MelodySource()
    /// A stand-in is never connected unasked.
    var speakersLabel = "Virtual speakers (stand-in)"
    private var ownName: String?
    private var state = MemberDevice.State.ready
    func rename(_ name: String) { lock.withLock { ownName = name } }
    func stopSpeakers() { lock.withLock { state = .stopped } }
    private(set) var server: MemberServer?

    init(_ street: Street) throws {
        self.street = street
        identity = try .ephemeral()
        groups = try GroupHolder(store: GroupStore(store: ProbeStore()))
    }
    deinit { server?.stop() }

    var key: Data { identity.publicKey }
    var configuration: GroupConfiguration? { groups.current?.configuration }
    var labels: Set<String> { Set(configuration?.members.map(\.label) ?? []) }
    var isHub: Bool { configuration?.hub?.publicKey == key }
    var waiting: Int { lock.withLock { approved.count } }
    func approve(_ other: Home, _ label: String) {
        lock.withLock { approved[other.identity.spkiDigest] = label }
        other.lock.withLock { other.ownName = other.ownName ?? label }
    }

    func start() throws {
        let made = try MemberServer(
            .init(
                identity: identity, groups: groups, approved: { [unowned self] in lock.withLock { approved } },
                onAdmitted: { [unowned self] digest in lock.withLock { approved[digest] = nil } },
                tcpPort: 0, udpPort: 0),
            sink: SilentSpeakers(), devices: .init(
                list: { [unowned self] in
                    [
                        MemberDevice(id: 11, kind: .sound, part: .provides, state: .ready, label: speakersLabel),
                        MemberDevice(id: 12, kind: .sound, part: .uses, state: lock.withLock { state }, label: "Speakers"),
                    ]
                }, name: { [unowned self] in lock.withLock { ownName ?? "Home" } }, sound: melody),
            find: { [street] in street.addresses },
            onEvent: { _ in })
        server = made
        street.add(try made.port())
    }
    func stop() { server?.stop(); server = nil }
}

private func eventually(_ seconds: Double = 12, _ condition: () -> Bool) -> Bool {
    let deadline = Date(timeIntervalSinceNow: seconds)
    while Date() < deadline {
        if condition() { return true }
        Thread.sleep(forTimeInterval: 0.01)
    }
    return condition()
}

@Test func onlyTheHubChangesTheGroupAndOnlyWhenSomethingIsNew() throws {
    let street = Street()
    let hub = try Home(street), other = try Home(street)
    #expect(throws: GroupEditError.notTheHub) { try hub.groups.edit(by: hub.identity) { _ in } }
    try hub.groups.create(by: hub.identity, label: "Mac")
    #expect(hub.isHub && hub.labels == ["Mac"])
    #expect(throws: GroupEditError.alreadyInAGroup) { try hub.groups.create(by: hub.identity, label: "Mac") }
    #expect(throws: GroupEditError.notTheHub) { try hub.groups.edit(by: other.identity) { _ in } }

    try hub.groups.edit(by: hub.identity) { $0.add(other.key, label: "PC") }
    let sound = GroupDraft.Route(kind: .sound, from: other.key, to: hub.key, fromDevice: 1, toDevice: 2)
    let clipboard = GroupDraft.Route(kind: .clipboard, from: hub.key, to: nil)
    try hub.groups.edit(by: hub.identity) { $0.add(sound); $0.add(clipboard) }
    let revision = hub.configuration?.revision
    #expect(revision == 3)
    #expect(try !hub.groups.edit(by: hub.identity) { $0.add(sound) })
    #expect(hub.configuration?.revision == revision)
    // A removed computer takes its routes with it, and the hub cannot remove itself.
    try hub.groups.edit(by: hub.identity) { $0.remove(other.key); $0.remove(hub.key) }
    let left = GroupDraft(try #require(hub.configuration))
    #expect(left.members.map(\.label) == ["Mac"] && left.routes == [clipboard])
}

@Test func aMacCanBeTheHubForSeveralComputersAndPassThatOn() throws {
    let street = Street()
    let homes = try (0..<3).map { _ in try Home(street) }
    let (mac, pc, third) = (homes[0], homes[1], homes[2])
    try mac.groups.create(by: mac.identity, label: "Mac")
    mac.approve(pc, "PC")
    pc.approve(mac, "Mac")
    third.approve(mac, "Mac")
    try homes.forEach { try $0.start() }
    #expect(eventually { pc.labels == ["Mac", "PC"] })
    Thread.sleep(forTimeInterval: 0.5)
    #expect(third.configuration == nil && mac.labels == ["Mac", "PC"], "nobody approved it on the hub")
    mac.approve(third, "Third")
    #expect(eventually { homes.allSatisfy { $0.labels == ["Mac", "PC", "Third"] } })
    #expect(eventually { mac.waiting == 0 }, "an approval is used once")

    // The third computer is away while the hub moves.
    third.stop()
    try mac.groups.moveHub(to: pc.key, by: mac.identity)
    #expect(throws: GroupEditError.hubIsMoving) { try mac.groups.edit(by: mac.identity) { $0.rename(mac.key, to: "Late") } }
    #expect(eventually { pc.isHub && mac.configuration?.hub?.publicKey == pc.key })
    #expect(mac.configuration?.term == 2 && mac.configuration?.members.contains { $0.role == .backup } == false)
    #expect(throws: GroupEditError.notTheHub) { try mac.groups.edit(by: mac.identity) { $0.remove(pc.key) } }
    mac.rename("Old hub")
    try third.start()
    #expect(eventually { homes.allSatisfy { $0.labels == ["Old hub", "PC", "Third"] } }, "\(homes.map(\.labels))")

    // A removed computer stays out, although it still knows the others.
    try pc.groups.edit(by: pc.identity) { $0.remove(third.key) }
    #expect(eventually { mac.labels == ["Old hub", "PC"] })
    third.stop()
    try third.start()
    Thread.sleep(forTimeInterval: 1)
    #expect(pc.labels == ["Old hub", "PC"])
    homes.forEach { $0.stop() }
}

@Test func soundGoesWhereARouteTakesItAndNowhereElse() throws {
    let street = Street()
    let (mac, pc) = (try Home(street), try Home(street))
    try mac.groups.create(by: mac.identity, label: "Mac")
    mac.approve(pc, "PC")
    pc.approve(mac, "Mac")
    try mac.start()
    try pc.start()
    #expect(eventually { pc.labels == ["Mac", "PC"] && mac.server!.peers.count == 1 })
    Thread.sleep(forTimeInterval: 0.5)
    #expect(!mac.melody.isPlaying && !pc.melody.isPlaying, "nothing plays without a route")

    let there = GroupDraft.Route(kind: .sound, from: mac.key, to: pc.key, fromDevice: 11, toDevice: 12)
    let back = GroupDraft.Route(kind: .sound, from: pc.key, to: mac.key, fromDevice: 11, toDevice: 12)
    try mac.groups.edit(by: mac.identity) { $0.add(there); $0.add(back) }
    func heard(_ home: Home) -> ReceiverMetrics { home.server!.peers[0].metrics }
    #expect(eventually { [mac, pc].allSatisfy { heard($0).audioPackets > 200 } }, "\(heard(pc)) \(heard(mac))")
    #expect([mac, pc].allSatisfy { heard($0).missingPackets == 0 && heard($0).droppedDatagrams == 0 })

    try mac.groups.edit(by: mac.identity) { $0.remove(there) }
    #expect(eventually { pc.server!.peers[0].playing.isEmpty && !mac.melody.isPlaying })
    #expect(pc.melody.isPlaying && !mac.server!.peers[0].playing.isEmpty, "the other way goes on")
    [mac, pc].forEach { $0.stop() }
    #expect(eventually { !pc.melody.isPlaying })
}

@Test func theMelodyIsQuietAndDoesNotClick() {
    let samples = (0..<200).flatMap { packet -> [Int] in
        let data = MelodySource.packet(at: packet * 240)
        return stride(from: 0, to: data.count, by: 4).map { Int(Int16(bitPattern: UInt16(data[$0]) | UInt16(data[$0 + 1]) << 8)) }
    }
    let steps = zip(samples, samples.dropFirst()).map { abs($0 - $1) }
    #expect(samples.max()! > 1_000 && samples.max()! < 2_000 && steps.max()! < 200)
}

@Test func theHubKnowsTheDevicesAndTheNamesOfTheOthers() throws {
    let street = Street()
    let (mac, pc) = (try Home(street), try Home(street))
    try mac.groups.create(by: mac.identity, label: "Mac")
    mac.approve(pc, "PC")
    pc.approve(mac, "Mac")
    mac.rename("Mac")
    pc.rename("Studio PC")
    try mac.start()
    try pc.start()
    // The name given at pairing is only a placeholder, and everybody hears of the real one.
    #expect(eventually { mac.labels == ["Mac", "Studio PC"] && pc.labels == mac.labels })
    #expect(eventually { mac.server!.peer(pc.key)?.devices?.devices.map(\.id) == [11, 12] })
    #expect(eventually { pc.server!.peer(mac.key)?.devices?.name == "Mac" })
    pc.rename("Office PC")
    pc.stopSpeakers()
    #expect(eventually { mac.server!.peer(pc.key)?.devices?.devices.last?.state == .stopped })
    #expect(eventually { pc.labels == ["Mac", "Office PC"] && mac.server!.peer(pc.key)?.label == "Office PC" })
    [mac, pc].forEach { $0.stop() }
}

@Test func aNewComputerGetsTheSoundAndEditsNeedAFreshLook() throws {
    let street = Street()
    let (mac, pc) = (try Home(street), try Home(street))
    pc.speakersLabel = "Sound of this computer"
    try mac.groups.create(by: mac.identity, label: "Mac")
    mac.approve(pc, "PC")
    pc.approve(mac, "Mac")
    try mac.start()
    try pc.start()
    let sound = GroupDraft.Route(kind: .sound, from: pc.key, to: mac.key, fromDevice: 11, toDevice: 12)
    func routes() -> [GroupDraft.Route] { mac.configuration.map { GroupDraft($0).routes } ?? [] }
    #expect(eventually { routes() == [sound] && mac.waiting == 0 })

    let server = try #require(mac.server), seen = try #require(server.routing())
    #expect(seen.isHub)
    let route = try #require(seen.rules.group.routes.first)
    try server.change(seen, adding: [GroupRoute(kind: .input, from: 0, to: 1)], removing: [route])
    #expect(routes().map(\.kind) == [.input])
    #expect(throws: GroupEditError.outdated) { try server.change(seen, adding: [route], removing: []) }
    #expect(eventually { pc.configuration == mac.configuration })
    // What the user took away stays away when the computer comes back.
    pc.stop()
    try pc.start()
    Thread.sleep(forTimeInterval: 1.5)
    #expect(routes().map(\.kind) == [.input])
    let member = try #require(pc.server), there = try #require(member.routing())
    #expect(throws: GroupEditError.notTheHub) { try member.change(there, adding: [], removing: []) }
}
