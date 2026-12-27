import CryptoKit
import Foundation
import GhostMediaCore

public enum DeviceKind: UInt32, CaseIterable, Sendable {
    case sound = 1, microphone, camera, input, clipboard, screen
}

public enum GroupRole: UInt32, Sendable {
    case member, hub, backup
}

public struct GroupMember: Equatable, Sendable {
    /// The raw Ed25519 key, which is the member's identity.
    public var publicKey: Data
    public var role: GroupRole
    public var label: String

    public init(publicKey: Data, role: GroupRole = .member, label: String) {
        (self.publicKey, self.role, self.label) = (publicKey, role, label)
    }
}

/// Allows `to` to use a device of `from`. The two are positions in the member list.
public struct GroupRoute: Equatable, Sendable {
    /// Takes the place of `to` in a route for the clipboard.
    public static let nobody = UInt32(GM_GROUP_NOBODY)

    public var kind: DeviceKind
    public var from: UInt32
    public var to: UInt32
    public var fromDevice: UInt64
    public var toDevice: UInt64

    public init(kind: DeviceKind, from: UInt32, to: UInt32, fromDevice: UInt64 = 0, toDevice: UInt64 = 0) {
        (self.kind, self.from, self.to) = (kind, from, to)
        (self.fromDevice, self.toDevice) = (fromDevice, toDevice)
    }

    var raw: gm_group_route {
        gm_group_route(kind: kind.rawValue, from: from, to: to, from_device: fromDevice, to_device: toDevice)
    }
}

/// `other`'s monitor touches that edge of `member`'s monitor.
public struct GroupPlace: Equatable, Sendable {
    public var member: UInt32
    public var other: UInt32
    public var edge: InputEdge
    public var monitor: UInt32
    public var otherMonitor: UInt32
    public var offset: Int32

    public init(member: UInt32, other: UInt32, edge: InputEdge, monitor: UInt32, otherMonitor: UInt32, offset: Int32) {
        (self.member, self.other, self.edge) = (member, other, edge)
        (self.monitor, self.otherMonitor, self.offset) = (monitor, otherMonitor, offset)
    }
}

/// Names one configuration exactly.
public struct GroupVersion: Equatable, Sendable {
    public var groupID: Data
    public var term: UInt32
    public var revision: UInt32
    public var sha256: Data

    public init(groupID: Data, term: UInt32, revision: UInt32, sha256: Data) {
        (self.groupID, self.term, self.revision, self.sha256) = (groupID, term, revision, sha256)
    }

    init(raw: gm_member_group) {
        self.init(
            groupID: fixedBytes(raw.id), term: raw.term, revision: raw.revision, sha256: fixedBytes(raw.sha256))
    }

    func raw() throws -> gm_member_group {
        var raw = gm_member_group()
        (raw.term, raw.revision) = (term, revision)
        try setFixedBytes(&raw.id, to: groupID)
        try setFixedBytes(&raw.sha256, to: sha256)
        return raw
    }

    /// Whether the other one replaces this one, if both belong to the same group.
    public func isOlder(than other: GroupVersion) -> Bool { (term, revision) < (other.term, other.revision) }
}

/// Who belongs to the group and what each may do with the others, docs/13. This says nothing
/// about who signed it.
public struct GroupConfiguration: Equatable, Sendable {
    public static let maximumBytes = Int(GM_MEMBER_GROUP_MAX_BYTES)

    public var groupID: Data
    public var term: UInt32
    public var revision: UInt32
    public private(set) var members: [GroupMember]
    public private(set) var routes: [GroupRoute]
    /// To see what could be connected if some of them were gone.
    public func without(_ gone: [GroupRoute]) -> Self {
        var next = self
        next.routes.removeAll(where: gone.contains)
        return next
    }
    public private(set) var places: [GroupPlace]

    /// Sorts the lists as the encoding needs, and corrects the positions in them to match.
    public init(
        groupID: Data, term: UInt32, revision: UInt32, members: [GroupMember],
        routes: [GroupRoute] = [], places: [GroupPlace] = []
    ) throws {
        (self.groupID, self.term, self.revision) = (groupID, term, revision)
        (self.members, self.routes, self.places) = (members, routes, places)
        self = try withRaw { raw in
            try ProtocolCore.requireOK(gm_group_sort(raw), operation: "gm_group_sort")
            try ProtocolCore.requireOK(gm_group_validate(raw), operation: "gm_group_validate")
            return try GroupConfiguration(raw: raw.pointee)
        }
    }

    public init(decoding data: Data) throws {
        var members = [gm_group_member](repeating: .init(), count: Int(GM_GROUP_MAX_MEMBERS))
        var routes = [gm_group_route](repeating: .init(), count: Int(GM_GROUP_MAX_ROUTES))
        var places = [gm_group_place](repeating: .init(), count: Int(GM_GROUP_MAX_MEMBERS))
        self = try Self.withLists(&members, &routes, &places) { raw in
            let status = data.withUnsafeBytes { gm_group_decode($0.gmBytes, raw) }
            try ProtocolCore.requireOK(status, operation: "gm_group_decode")
            return try GroupConfiguration(raw: raw.pointee)
        }
    }

    public func encoded() throws -> Data {
        try withRaw { raw in
            var output = Data(count: Self.maximumBytes)
            var written = 0
            let status = output.withUnsafeMutableBytes { gm_group_encode(raw, $0.gmMutableBytes, &written) }
            try ProtocolCore.requireOK(status, operation: "gm_group_encode")
            return Data(output.prefix(written))
        }
    }

    public func version() throws -> GroupVersion {
        GroupVersion(
            groupID: groupID, term: term, revision: revision, sha256: Data(SHA256.hash(data: try encoded())))
    }

    public var hub: GroupMember? { members.first { $0.role == .hub } }

    public func position(ofPublicKey key: Data) -> UInt32? {
        members.firstIndex { $0.publicKey == key }.map(UInt32.init)
    }

    /// Finds the member that a TLS connection proved to be.
    public func member(withSPKIDigest digest: Data) -> GroupMember? {
        members.first { (try? ProtocolCore.spkiDigest(forPublicKey: $0.publicKey)) == digest }
    }

    /// Whether a route covers exactly this.
    public func allows(_ route: GroupRoute) -> Bool {
        var wanted = route.raw
        return (try? withRaw { gm_group_allows($0, &wanted) }) == 1
    }

    /// Throws unless `next` may replace this one. Check its signature first.
    public func checkNext(_ next: GroupConfiguration) throws {
        try withRaw { current in
            try next.withRaw { next in
                try ProtocolCore.requireOK(gm_group_check_next(current, next), operation: "gm_group_check_next")
            }
        }
    }

    // MARK: The C form

    private init(raw: gm_group_config) throws {
        groupID = fixedBytes(raw.group_id)
        (term, revision) = (raw.term, raw.revision)
        members = try UnsafeBufferPointer(start: raw.members, count: raw.member_count).map {
            GroupMember(
                publicKey: fixedBytes($0.public_key), role: try known(GroupRole(rawValue: $0.role)),
                label: fixedText($0.label))
        }
        routes = try UnsafeBufferPointer(start: raw.routes, count: raw.route_count).map {
            GroupRoute(
                kind: try known(DeviceKind(rawValue: $0.kind)), from: $0.from, to: $0.to,
                fromDevice: $0.from_device, toDevice: $0.to_device)
        }
        places = try UnsafeBufferPointer(start: raw.places, count: raw.place_count).map {
            GroupPlace(
                member: $0.member, other: $0.other, edge: try known(InputEdge(rawValue: $0.edge)),
                monitor: $0.monitor, otherMonitor: $0.other_monitor, offset: $0.offset)
        }
    }

    func withRaw<T>(_ body: (UnsafeMutablePointer<gm_group_config>) throws -> T) throws -> T {
        var members = try members.map { member in
            var raw = gm_group_member()
            try setFixedBytes(&raw.public_key, to: member.publicKey)
            raw.role = member.role.rawValue
            try setFixedText(&raw.label, to: member.label)
            return raw
        }
        var routes = routes.map(\.raw)
        var places = places.map {
            gm_group_place(
                member: $0.member, other: $0.other, edge: $0.edge.rawValue, monitor: $0.monitor,
                other_monitor: $0.otherMonitor, offset: $0.offset)
        }
        return try Self.withLists(&members, &routes, &places) { raw in
            (raw.pointee.term, raw.pointee.revision) = (term, revision)
            try setFixedBytes(&raw.pointee.group_id, to: groupID)
            return try body(raw)
        }
    }

    private static func withLists<T>(
        _ members: inout [gm_group_member], _ routes: inout [gm_group_route], _ places: inout [gm_group_place],
        _ body: (UnsafeMutablePointer<gm_group_config>) throws -> T
    ) throws -> T {
        try members.withUnsafeMutableBufferPointer { members in
            try routes.withUnsafeMutableBufferPointer { routes in
                try places.withUnsafeMutableBufferPointer { places in
                    var raw = gm_group_config()
                    raw.struct_size = MemoryLayout<gm_group_config>.size
                    raw.abi_version = UInt32(GM_ABI_VERSION)
                    (raw.members, raw.member_count) = (members.baseAddress, members.count)
                    (raw.routes, raw.route_count) = (routes.baseAddress, routes.count)
                    (raw.places, raw.place_count) = (places.baseAddress, places.count)
                    return try body(&raw)
                }
            }
        }
    }
}

extension ProtocolCore {
    /// The digest that TLS pins, for the raw key that names a member.
    public static func spkiDigest(forPublicKey key: Data) throws -> Data {
        var spki = Data(count: Int(GM_GROUP_SPKI_BYTES))
        let status = key.withUnsafeBytes { key in
            spki.withUnsafeMutableBytes { gm_group_key_spki(key.gmBytes, $0.gmMutableBytes) }
        }
        try requireOK(status, operation: "gm_group_key_spki")
        return Data(SHA256.hash(data: spki))
    }
}

// MARK: Fixed arrays, which Swift sees as tuples

extension UnsafeRawBufferPointer {
    var gmBytes: gm_bytes { gm_bytes(data: bindMemory(to: UInt8.self).baseAddress, size: count) }
}

extension UnsafeMutableRawBufferPointer {
    var gmMutableBytes: gm_mut_bytes { gm_mut_bytes(data: bindMemory(to: UInt8.self).baseAddress, size: count) }
}

func fixedBytes<T>(_ value: T) -> Data { withUnsafeBytes(of: value) { Data($0) } }

func fixedText<T>(_ value: T) -> String {
    withUnsafeBytes(of: value) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
}

func setFixedBytes<T>(_ destination: inout T, to data: Data) throws {
    guard data.count == MemoryLayout<T>.size else {
        throw ProtocolCoreError.callFailed(
            operation: "copy_fixed_bytes", status: "expected \(MemoryLayout<T>.size) bytes, got \(data.count)")
    }
    _ = withUnsafeMutableBytes(of: &destination) { data.copyBytes(to: $0) }
}

/// Leaves room for the final zero. A zero inside would cut the text short, so it is refused.
func setFixedText<T>(_ destination: inout T, to text: String) throws {
    let bytes = Data(text.utf8)
    guard bytes.count < MemoryLayout<T>.size, !bytes.contains(0) else {
        throw ProtocolCoreError.callFailed(operation: "copy_fixed_text", status: "too long, or holds a zero")
    }
    withUnsafeMutableBytes(of: &destination) {
        $0.initializeMemory(as: UInt8.self, repeating: 0)
        $0.copyBytes(from: bytes)
    }
}

func known<T>(_ value: T?) throws -> T {
    guard let value else { throw ProtocolCoreError.callFailed(operation: "\(T.self)", status: "unknown value") }
    return value
}
