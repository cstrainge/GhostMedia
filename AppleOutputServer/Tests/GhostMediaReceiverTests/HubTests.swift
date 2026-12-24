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
    private var server: MemberServer?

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
    func approve(_ other: Home, _ label: String) { lock.withLock { approved[other.identity.spkiDigest] = label } }

    func start() throws {
        let made = try MemberServer(
            .init(
                identity: identity, groups: groups, approved: { [unowned self] in lock.withLock { approved } },
                onAdmitted: { [unowned self] digest in lock.withLock { approved[digest] = nil } },
                tcpPort: 0, udpPort: 0),
            sink: SilentOutput(), devices: .init(list: { [] }), find: { [street] in street.addresses },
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
    #expect(mac.waiting == 0, "an approval is used once")

    // The third computer is away while the hub moves.
    third.stop()
    try mac.groups.moveHub(to: pc.key, by: mac.identity)
    #expect(throws: GroupEditError.hubIsMoving) { try mac.groups.edit(by: mac.identity) { $0.rename(mac.key, to: "Late") } }
    #expect(eventually { pc.isHub && mac.configuration?.hub?.publicKey == pc.key })
    #expect(mac.configuration?.term == 2 && mac.configuration?.members.contains { $0.role == .backup } == false)
    #expect(throws: GroupEditError.notTheHub) { try mac.groups.edit(by: mac.identity) { $0.remove(pc.key) } }
    try pc.groups.edit(by: pc.identity) { $0.rename(mac.key, to: "Old hub") }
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
