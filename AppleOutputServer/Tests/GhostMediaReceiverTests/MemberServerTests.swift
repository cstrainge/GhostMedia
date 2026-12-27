import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// One computer as the app runs it, with a clipboard.
private final class Desk: @unchecked Sendable {
    let identity: AppleOutputIdentity
    let groups: GroupHolder
    let board = SharedBoard()
    let clipboard: LiveClipboard
    private let lock = NSLock()
    private var log: [MemberServer.Event] = []
    var server: MemberServer!
    var events: [MemberServer.Event] { lock.withLock { log } }

    init() throws {
        identity = try .ephemeral()
        groups = try GroupHolder(store: GroupStore(store: ProbeStore()))
        clipboard = LiveClipboard(pasteboard: board)
        clipboard.setPermitted(true)
    }

    func start(_ name: String, hub: Desk, finds addresses: [MemberNetwork.Address]) throws {
        server = try MemberServer(
            .init(
                identity: identity, groups: groups, approved: { [hub.identity.spkiDigest: "Hub"] },
                tcpPort: 0, udpPort: 0),
            sink: SilentOutput(), devices: .init(list: { [] }, name: { name }, clipboard: clipboard),
            find: { addresses },
            onEvent: { [unowned self] event in lock.withLock { log.append(event) } })
    }
    func address() throws -> MemberNetwork.Address { .init(host: "127.0.0.1", port: try server.port()) }
}

private func eventually(_ seconds: Double = 8, _ condition: () -> Bool) -> Bool {
    let deadline = Date(timeIntervalSinceNow: seconds)
    while Date() < deadline {
        if condition() { return true }
        Thread.sleep(forTimeInterval: 0.01)
    }
    return condition()
}

@Test func theAppSharesTheClipboardByItselfAndFollowsBothSwitches() throws {
    let hub = try Desk(), mac = try Desk()
    let group = try SignedGroup(
        signing: GroupConfiguration(
            groupID: Data(repeating: 7, count: 16), term: 1, revision: 1,
            members: [
                GroupMember(publicKey: hub.identity.publicKey, role: .hub, label: "The hub"),
                GroupMember(publicKey: mac.identity.publicKey, label: "The Mac"),
            ],
            routes: (0..<2).map { GroupRoute(kind: .clipboard, from: $0, to: GroupRoute.nobody) }),
        by: hub.identity)
    for desk in [hub, mac] {
        try desk.groups.accept(group, from: hub.identity.publicKey, ownKey: desk.identity.publicKey)
    }
    func crosses(_ text: String, from: Desk, to: Desk) -> Bool {
        from.board.copy(text)
        return eventually(1) { to.board.read(.text) == Data(text.utf8) }
    }
    /// Sharing may need a moment to begin.
    func isShared(_ round: String) -> Bool {
        var count = 0
        func arrives(_ from: Desk, _ to: Desk) -> Bool {
            for _ in 0..<8 {
                count += 1
                if crosses("\(round) \(count)", from: from, to: to) { return true }
            }
            return false
        }
        return arrives(hub, mac) && arrives(mac, hub)
    }
    try hub.start("The hub", hub: hub, finds: [])
    try mac.start("The Mac", hub: hub, finds: [hub.address()])
    #expect(isShared("first"))
    #expect(mac.server.peers.map(\.label) == ["The hub"] && hub.server.peers.map(\.label) == ["The Mac"])

    // The Mac opened the session, so it asks again. Either switch ends the sharing.
    for desk in [hub, mac] {
        desk.clipboard.setPermitted(false)
        Thread.sleep(forTimeInterval: 0.3)
        #expect(!crosses("private", from: hub, to: mac))
        #expect(!crosses("private too", from: mac, to: hub))
        desk.clipboard.setPermitted(true)
        #expect(isShared("after a switch"))
    }
    // The switches change the device lists, but not the session.
    #expect(mac.events.filter { $0 != .changed } == [.joined(label: "The hub"), .needs([.clipboard])], "one session all along")

    mac.server.stop()
    #expect(eventually { hub.events.last == .left(label: "The Mac", why: "goodbye") })
    #expect(hub.server.peers.isEmpty)
    hub.server.stop()
}
