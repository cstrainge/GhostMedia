import Foundation
import GhostMediaCore

/// What the routing screen asks the shared rules, so that both apps answer alike.
public struct RouteRules: Equatable, Sendable {
    /// What is known of a member now. The last list of a computer that is away may stay.
    public struct Known: Equatable, Sendable {
        public var isReached: Bool
        public var list: MemberDeviceList?
        public init(isReached: Bool, list: MemberDeviceList?) { (self.isReached, self.list) = (isReached, list) }
    }

    /// In the order in which they count, if the two ends of a route differ.
    public enum Condition: UInt32, Comparable, Sendable {
        case ready = 1, stopped, notPermitted, missing, unknown, away
        public static func < (a: Self, b: Self) -> Bool { a.rawValue < b.rawValue }
    }

    /// One end of a line. For input, the part says who controls. A clipboard has no part.
    public struct Port: Hashable, Sendable {
        public var member: UInt32
        public var kind: DeviceKind
        public var part: MemberDevice.Part?
        public var device: UInt64
        public init(member: UInt32, kind: DeviceKind, part: MemberDevice.Part?, device: UInt64 = 0) {
            (self.member, self.kind, self.part, self.device) = (member, kind, part, device)
        }
        fileprivate var raw: gm_route_port {
            gm_route_port(member: member, kind: kind.rawValue, part: part?.rawValue ?? 0, device: device)
        }
    }

    public enum Joining: Equatable, Sendable {
        /// `replacing` goes when these are added.
        case fits(adding: [GroupRoute], replacing: GroupRoute?)
        case exists, otherKind, sameSide, sameComputer, full
        /// A device that is gone takes no new connections.
        case notThere
    }

    public var group: GroupConfiguration
    /// In the order of the group's members.
    public var known: [Known]

    public init(group: GroupConfiguration, known: [Known]) { (self.group, self.known) = (group, known) }

    /// Why a route does nothing, and on which member. Whether it runs, only its stream can tell.
    public func condition(of route: GroupRoute) throws -> (condition: Condition, member: UInt32?) {
        try withRaw { group, known in
            var (route, state, member) = (route.raw, UInt32(0), UInt32(0))
            try ProtocolCore.requireOK(
                gm_route_state(group, known.baseAddress, known.count, &route, &state, &member),
                operation: "gm_route_state")
            let condition = try GhostMediaProtocolBridge.known(Condition(rawValue: state))
            return (condition, member == GroupRoute.nobody ? nil : member)
        }
    }

    /// What connecting two ports would do, in either order. It changes nothing.
    public func joining(_ a: Port, _ b: Port) -> Joining {
        (try? withRaw { group, known -> Joining in
            var (a, b, edit) = (a.raw, b.raw, gm_route_edit())
            try ProtocolCore.requireOK(
                gm_route_join(group, known.baseAddress, known.count, &a, &b, &edit), operation: "gm_route_join")
            func route(_ raw: gm_group_route) throws -> GroupRoute {
                GroupRoute(
                    kind: try GhostMediaProtocolBridge.known(DeviceKind(rawValue: raw.kind)), from: raw.from, to: raw.to,
                    fromDevice: raw.from_device, toDevice: raw.to_device)
            }
            switch edit.verdict {
            case GM_ROUTE_FITS.rawValue, GM_ROUTE_REPLACES.rawValue:
                let adding = try [edit.add.0, edit.add.1].prefix(Int(edit.add_count)).map(route)
                let replaces = edit.verdict == GM_ROUTE_REPLACES.rawValue
                return .fits(adding: adding, replacing: replaces ? try route(edit.remove) : nil)
            case GM_ROUTE_EXISTS.rawValue: return .exists
            case GM_ROUTE_OTHER_KIND.rawValue: return .otherKind
            case GM_ROUTE_SAME_SIDE.rawValue: return .sameSide
            case GM_ROUTE_SAME_COMPUTER.rawValue: return .sameComputer
            case GM_ROUTE_FULL.rawValue: return .full
            default: return .notThere
            }
        }) ?? .notThere
    }

    private func withRaw<T>(
        _ body: (UnsafeMutablePointer<gm_group_config>, UnsafeBufferPointer<gm_route_member>) throws -> T
    ) throws -> T {
        let devices = try known.flatMap { try $0.list?.devices.map { try $0.raw() } ?? [] }
        return try devices.withUnsafeBufferPointer { devices in
            var next = 0
            let members = known.map { known in
                let count = known.list?.devices.count ?? 0
                defer { next += count }
                return gm_route_member(
                    reached: known.isReached ? 1 : 0, listed: known.list == nil ? 0 : 1,
                    input_state: known.list?.input.rawValue ?? 0, clipboard_state: known.list?.clipboard.rawValue ?? 0,
                    devices: count == 0 ? nil : devices.baseAddress! + next, device_count: count)
            }
            return try members.withUnsafeBufferPointer { members in try group.withRaw { try body($0, members) } }
        }
    }
}

/// The group as this computer knows it now.
public struct RoutingStatus: Equatable, Sendable {
    public var rules: RouteRules
    /// This computer's position.
    public var own: UInt32
    public init(rules: RouteRules, own: UInt32) { (self.rules, self.own) = (rules, own) }
    /// Only the hub changes the routes.
    public var isHub: Bool { rules.group.members[Int(own)].role == .hub }
}

public protocol RoutingService: AnyObject, Sendable {
    /// Nil until this computer belongs to a group.
    func routing() -> RoutingStatus?
    /// On the hub: changes what the user saw. Throws if that is no longer how it is.
    func change(_ seen: RoutingStatus, adding: [GroupRoute], removing: [GroupRoute]) throws
}
