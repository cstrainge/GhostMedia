import Foundation
import GhostMediaProtocolBridge

/// A configuration that the hub is changing. It names members by their keys, because positions
/// move when somebody joins or leaves.
public struct GroupDraft: Equatable, Sendable {
    public struct Route: Hashable, Sendable {
        public var kind: DeviceKind
        public var from: Data
        /// Nil for a clipboard, which has no one end.
        public var to: Data?
        public var fromDevice: UInt64
        public var toDevice: UInt64

        public init(kind: DeviceKind, from: Data, to: Data?, fromDevice: UInt64 = 0, toDevice: UInt64 = 0) {
            (self.kind, self.from, self.to) = (kind, from, to)
            (self.fromDevice, self.toDevice) = (fromDevice, toDevice)
        }
    }

    public struct Place: Hashable, Sendable {
        public var member: Data
        public var other: Data
        public var edge: InputEdge
        public var monitor: UInt32
        public var otherMonitor: UInt32
        public var offset: Int32
    }

    public private(set) var members: [GroupMember]
    public private(set) var routes: [Route]
    public var places: [Place]

    public init(_ group: GroupConfiguration) {
        let members = group.members
        func key(_ position: UInt32) -> Data { members[Int(position)].publicKey }
        self.members = members
        routes = group.routes.map { Self.named($0, in: group) }
        places = group.places.map {
            Place(
                member: key($0.member), other: key($0.other), edge: $0.edge, monitor: $0.monitor,
                otherMonitor: $0.otherMonitor, offset: $0.offset)
        }
    }

    /// Its positions must be those of `group`.
    public static func named(_ route: GroupRoute, in group: GroupConfiguration) -> Route {
        func key(_ position: UInt32) -> Data { group.members[Int(position)].publicKey }
        return Route(
            kind: route.kind, from: key(route.from), to: route.to == GroupRoute.nobody ? nil : key(route.to),
            fromDevice: route.fromDevice, toDevice: route.toDevice)
    }

    /// The first routes of a computer that has just joined: the sound, in every direction that has
    /// a real device. The same on both platforms. A route that is there stays as it is.
    public mutating func addStartingRoutes(
        hub: Data, _ hubDevices: [MemberDevice], other: Data, _ otherDevices: [MemberDevice]
    ) {
        for (from, provided, to, used) in [(hub, hubDevices, other, otherDevices), (other, otherDevices, hub, hubDevices)] {
            guard let source = provided.first(where: { $0.kind == .sound && $0.part == .provides && !$0.isStandIn }),
                let target = used.first(where: { $0.kind == .sound && $0.part == .uses && !$0.isStandIn }),
                !routes.contains(where: { $0.kind == .sound && $0.from == from && $0.to == to })
            else { continue }
            add(Route(kind: .sound, from: from, to: to, fromDevice: source.id, toDevice: target.id))
        }
    }

    public func member(_ key: Data) -> GroupMember? { members.first { $0.publicKey == key } }

    /// Does nothing if the computer is a member already.
    public mutating func add(_ key: Data, label: String) {
        guard member(key) == nil else { return }
        members.append(GroupMember(publicKey: key, label: label))
    }

    public mutating func rename(_ key: Data, to label: String) {
        guard let index = members.firstIndex(where: { $0.publicKey == key }) else { return }
        members[index].label = label
    }

    /// With its routes and places. The hub stays.
    public mutating func remove(_ key: Data) {
        guard let member = member(key), member.role != .hub else { return }
        members.removeAll { $0.publicKey == key }
        routes.removeAll { $0.from == key || $0.to == key }
        places.removeAll { $0.member == key || $0.other == key }
    }

    /// Does nothing if it is there.
    public mutating func add(_ route: Route) {
        if !routes.contains(route) { routes.append(route) }
    }

    public mutating func remove(_ route: Route) { routes.removeAll { $0 == route } }

    mutating func setRole(_ role: GroupRole, of key: Data) {
        guard let index = members.firstIndex(where: { $0.publicKey == key }) else { return }
        members[index].role = role
    }

    func configuration(groupID: Data, term: UInt32, revision: UInt32) throws -> GroupConfiguration {
        func position(_ key: Data) throws -> UInt32 {
            guard let index = members.firstIndex(where: { $0.publicKey == key }) else { throw GroupRefusal.invalid }
            return UInt32(index)
        }
        return try GroupConfiguration(
            groupID: groupID, term: term, revision: revision, members: members,
            routes: routes.map {
                GroupRoute(
                    kind: $0.kind, from: try position($0.from), to: try $0.to.map(position) ?? GroupRoute.nobody,
                    fromDevice: $0.fromDevice, toDevice: $0.toDevice)
            },
            places: places.map {
                GroupPlace(
                    member: try position($0.member), other: try position($0.other), edge: $0.edge,
                    monitor: $0.monitor, otherMonitor: $0.otherMonitor, offset: $0.offset)
            })
    }
}

/// Why this computer may not change the group.
public enum GroupEditError: Error, Equatable, Sendable {
    /// Only the hub changes it.
    case notTheHub
    /// The hub is moving to another computer, which may have signed a change already.
    case hubIsMoving
    case alreadyInAGroup
    case notAMember
    /// Someone changed the group after the user looked at it.
    case outdated
}

extension MemberDevice {
    /// It holds the place of a driver, so nothing is connected to it unasked.
    var isStandIn: Bool { label.hasSuffix("(stand-in)") }
}

extension GroupHolder {
    /// On the hub: an edit of the routes that the user saw.
    public func change(
        _ seen: GroupConfiguration, adding: [GroupRoute], removing: [GroupRoute], by identity: AppleOutputIdentity
    ) throws {
        try edit(by: identity) { draft in
            // Its positions could mean other computers now.
            guard draft == GroupDraft(seen) else { throw GroupEditError.outdated }
            for route in removing { draft.remove(GroupDraft.named(route, in: seen)) }
            for route in adding { draft.add(GroupDraft.named(route, in: seen)) }
        }
    }

    /// Makes a group with this computer as its hub and only member.
    public func create(by identity: AppleOutputIdentity, label: String) throws {
        try replace { current in
            guard current == nil else { throw GroupEditError.alreadyInAGroup }
            var random = SystemRandomNumberGenerator()
            let id = Data((0..<16).map { _ in UInt8.random(in: 0...255, using: &random) })
            return try SignedGroup(
                signing: GroupConfiguration(
                    groupID: id, term: 1, revision: 1,
                    members: [GroupMember(publicKey: identity.publicKey, role: .hub, label: label)]),
                by: identity)
        }
    }

    /// On the hub. Says whether anything changed. Do not use this holder in `change`.
    @discardableResult
    public func edit(by identity: AppleOutputIdentity, _ change: (inout GroupDraft) throws -> Void) throws -> Bool {
        try sign(by: identity) { draft in
            guard !draft.members.contains(where: { $0.role == .backup }) else { throw GroupEditError.hubIsMoving }
            try change(&draft)
        }
    }

    /// On the hub: asks another member to become the hub. It does so when it reads this, and until
    /// then nobody changes the group.
    public func moveHub(to key: Data, by identity: AppleOutputIdentity) throws {
        try edit(by: identity) { draft in
            guard draft.member(key)?.role == .member else { throw GroupEditError.notAMember }
            draft.setRole(.backup, of: key)
        }
    }

    /// Only if that computer is gone for good. If it has become the hub meanwhile, the group splits,
    /// and one part has to pair again.
    public func keepHub(by identity: AppleOutputIdentity) throws {
        try sign(by: identity) { draft in
            for member in draft.members where member.role == .backup { draft.setRole(.member, of: member.publicKey) }
        }
    }

    /// Becomes the hub if the present one has asked for it. Says whether it did.
    @discardableResult
    public func takeOver(by identity: AppleOutputIdentity) throws -> Bool {
        try replace { current in
            guard let current = current?.configuration,
                let own = current.members.first(where: { $0.publicKey == identity.publicKey }), own.role == .backup
            else { return nil }
            var draft = GroupDraft(current)
            if let hub = current.hub { draft.setRole(.member, of: hub.publicKey) }
            draft.setRole(.hub, of: own.publicKey)
            return try SignedGroup(
                signing: draft.configuration(groupID: current.groupID, term: current.term + 1, revision: 1),
                by: identity)
        }
    }

    private func sign(by identity: AppleOutputIdentity, _ change: (inout GroupDraft) throws -> Void) throws -> Bool {
        try replace { current in
            guard let current = current?.configuration, current.hub?.publicKey == identity.publicKey else {
                throw GroupEditError.notTheHub
            }
            var draft = GroupDraft(current)
            try change(&draft)
            // Under the present number first, only to see whether anything is different.
            var next = try draft.configuration(
                groupID: current.groupID, term: current.term, revision: current.revision)
            guard next != current else { return nil }
            next.revision += 1
            return try SignedGroup(signing: next, by: identity)
        }
    }
}
