import Foundation
import GhostMediaCore

/// The rules of one session between two members, docs/14, which both ends ask before they
/// send and after they receive.
public struct MemberSession: Sendable {
    public enum Phase: UInt32, Sendable { case hello, bind, ready, closed }

    /// Why the rules closed the session.
    public enum Problem: UInt32, Sendable {
        case none, brokeRules, tooManyRequests, notAMember, otherGroup, twoVersions
    }

    public struct Stream: Equatable, Sendable {
        public let id: UInt32
        public let kind: DeviceKind
        public let keyEpoch: UInt32
        /// This end asked for it.
        public let isOurs: Bool
        public let isStarted: Bool
        public let fromDevice: UInt64
        public let toDevice: UInt64

        init?(_ raw: gm_session_stream) {
            guard raw.id != 0, let kind = DeviceKind(rawValue: raw.kind) else { return nil }
            (id, self.kind, keyEpoch) = (raw.id, kind, raw.key_epoch)
            (isOurs, isStarted) = (raw.ours != 0, raw.started != 0)
            (fromDevice, toDevice) = (raw.from_device, raw.to_device)
        }
    }

    public enum Received: Sendable {
        /// Do what it says, and answer it if it is a request.
        case act(MemberMessage)
        /// Send this answer and do nothing else.
        case refuse(MemberMessage)
        /// It concerns a stream that has ended here. It may still answer a request.
        case ignore(MemberMessage)
        case close(Problem)
    }

    public enum SendError: Error, Equatable, Sendable {
        case notNow, noRoute, tooSoon
    }

    private var raw = gm_session()

    /// `group` is nil only for a computer that joins.
    public init(isOpener: Bool, ownKey: Data, peerKey: Data, group: GroupVersion?) throws {
        raw.struct_size = MemoryLayout<gm_session>.size
        var version = try group?.raw() ?? gm_member_group()
        let status = ownKey.withUnsafeBytes { own in
            peerKey.withUnsafeBytes { peer in
                withUnsafePointer(to: &version) {
                    gm_session_init(isOpener ? 1 : 0, own.gmBytes, peer.gmBytes, group == nil ? nil : $0, &raw)
                }
            }
        }
        try ProtocolCore.requireOK(status, operation: "gm_session_init")
    }

    public var isOpener: Bool { raw.opener != 0 }
    public var phase: Phase { Phase(rawValue: raw.phase) ?? .closed }
    public var problem: Problem { Problem(rawValue: raw.problem) ?? .brokeRules }
    /// Both ends have the same configuration, so streams may be opened and started.
    public var isInStep: Bool { withUnsafePointer(to: raw) { gm_session_in_step($0) } != 0 }
    public var peerGroup: GroupVersion? { raw.peer.has_group != 0 ? GroupVersion(raw: raw.peer.group) : nil }

    public var streams: [Stream] {
        withUnsafeBytes(of: raw.streams) { $0.bindMemory(to: gm_session_stream.self).compactMap(Stream.init) }
    }
    public func stream(_ id: UInt32) -> Stream? {
        withUnsafePointer(to: raw) { gm_session_find($0, id).flatMap { Stream($0.pointee) } }
    }

    /// Returns the JSON to send. Numbers a request, and the stream in the result of an open.
    public mutating func send(
        _ message: inout MemberMessage, group: GroupConfiguration?, nowNanoseconds: UInt64
    ) throws -> Data {
        var next = raw
        let status = try Self.withGroup(group) { gm_session_send(&next, $0, nowNanoseconds, &message.raw) }
        switch status {
        case GM_OK: break
        case GM_STATE_CONFLICT: throw SendError.notNow
        case GM_UNAUTHORIZED: throw SendError.noRoute
        case GM_LIMIT_EXCEEDED: throw SendError.tooSoon
        default: try ProtocolCore.requireOK(status, operation: "gm_session_send")
        }
        // Only a message that can be written counts as sent.
        let json = try message.encoded()
        raw = next
        return json
    }

    /// Reads and judges one message. Anything unreadable closes the session.
    public mutating func receive(
        _ json: Data, group: GroupConfiguration?, nowNanoseconds: UInt64
    ) throws -> Received {
        let session = raw
        guard
            var message = try? MemberMessage(decoding: json, answered: { id in
                withUnsafePointer(to: session) { MemberMessageKind(rawValue: gm_session_answered($0, id)) }
            })
        else {
            raw.phase = Phase.closed.rawValue
            raw.problem = Problem.brokeRules.rawValue
            return .close(.brokeRules)
        }
        var answer = MemberMessage()
        let outcome = try Self.withGroup(group) {
            gm_session_receive(&raw, $0, nowNanoseconds, &message.raw, &answer.raw)
        }
        switch outcome {
        case UInt32(GM_SESSION_ACT.rawValue): return .act(message)
        case UInt32(GM_SESSION_REFUSE.rawValue): return .refuse(answer)
        case UInt32(GM_SESSION_IGNORE.rawValue): return .ignore(message)
        default: return .close(problem)
        }
    }

    /// Call it after applying a configuration. Returns the streams that lost their route: end
    /// them, then send `groupChanged` and tell the other end about each. A phase of `closed`
    /// afterwards means that the session is over, and `problem` says why.
    public mutating func apply(_ group: GroupConfiguration) throws -> [Stream] {
        var version = try group.version().raw()
        var ended = [gm_session_stream](repeating: .init(), count: Int(GM_SESSION_MAX_STREAMS))
        var count: UInt32 = 0
        let status = try group.withRaw { gm_session_apply_group(&raw, $0, &version, &ended, &count) }
        if status != GM_OK, phase != .closed {
            try ProtocolCore.requireOK(status, operation: "gm_session_apply_group")
        }
        return ended.prefix(Int(count)).compactMap(Stream.init)
    }

    /// Whether a new connection to the same member takes the place of the present one.
    public static func newReplacesOld(
        oldIsOpener: Bool, newIsOpener: Bool, isSameBoot: Bool, ownKey: Data, peerKey: Data
    ) -> Bool {
        ownKey.withUnsafeBytes { own in
            peerKey.withUnsafeBytes { peer in
                gm_session_replaces(
                    oldIsOpener ? 1 : 0, newIsOpener ? 1 : 0, isSameBoot ? 1 : 0, own.gmBytes, peer.gmBytes)
            }
        } != 0
    }

    private static func withGroup<T>(
        _ group: GroupConfiguration?, _ body: (UnsafePointer<gm_group_config>?) throws -> T
    ) throws -> T {
        guard let group else { return try body(nil) }
        return try group.withRaw { try body($0) }
    }
}
