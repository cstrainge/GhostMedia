import Foundation
import GhostMediaCore

public enum InputEdge: UInt32, CaseIterable, Codable, Sendable {
    case left = 1, right, top, bottom

    public var opposite: InputEdge {
        switch self {
        case .left: .right
        case .right: .left
        case .top: .bottom
        case .bottom: .top
        }
    }
}

public enum InputRefusal: UInt32, Sendable {
    case permission = 1, locked, busy, unavailable
}

public enum InputLeaveReason: Equatable, Sendable {
    /// Which of the target's monitors and edges, and where along it, from 0 at the left or
    /// top to 65535.
    case edge(InputEdge, monitor: UInt32, position: UInt16)
    case shortcut, localInput, permission, locked, tooLate, ending
}

public enum InputButton: UInt32, CaseIterable, Sendable {
    case left = 1, right, middle, back, forward
}

/// Mouse counts since control began. They wrap.
public struct InputTotals: Equatable, Sendable {
    public var x: Int32
    public var y: Int32

    public init(x: Int32 = 0, y: Int32 = 0) {
        self.x = x
        self.y = y
    }
}

public enum InputEvent: Equatable, Sendable {
    /// The target's monitor, and its edge at which the pointer arrives.
    case enter(InputEdge, monitor: UInt32, position: UInt16)
    case accept
    case refuse(InputRefusal)
    case move(InputTotals)
    case button(InputButton, isDown: Bool, InputTotals)
    /// 120 is one notch, away from the user or rightward.
    /// 120 is a notch of a wheel, or 3 lines of fine scrolling from a trackpad.
    case wheel(vertical: Int32, horizontal: Int32, isFine: Bool = false, InputTotals)
    /// A HID usage. Never log it.
    case key(usagePage: UInt32, usage: UInt32, isDown: Bool)
    case leave(InputLeaveReason)
    case alive(microseconds: UInt64)
    case aliveReply(microseconds: UInt64)
}

public struct InputMessage: Equatable, Sendable {
    public let control: UInt32
    public let event: InputEvent

    public init(control: UInt32, event: InputEvent) {
        self.control = control
        self.event = event
    }
}

public enum InputStreamError: Error, Equatable, Sendable {
    case malformed
    case outOfSequence
    /// The connection has used every sequence number.
    case exhausted
}

/// Encodes and decodes the messages of one input connection, and numbers and checks both
/// directions. After an error, close the connection.
public struct InputMessageCodec: Sendable {
    public static let messageBytes = Int(GM_INPUT_MESSAGE_BYTES)

    private var lastSent: UInt32 = 0
    private var lastReceived: UInt32 = 0

    public init() {}

    public mutating func encode(_ message: InputMessage) throws -> Data {
        guard lastSent < .max else { throw InputStreamError.exhausted }
        var raw = Self.raw(message.event)
        raw.struct_size = MemoryLayout<gm_input_message>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
        raw.control = message.control
        raw.sequence = lastSent + 1
        var bytes = [UInt8](repeating: 0, count: Self.messageBytes)
        let status = bytes.withUnsafeMutableBufferPointer {
            gm_input_encode_message(&raw, gm_mut_bytes(data: $0.baseAddress, size: $0.count))
        }
        guard status == GM_OK else { throw InputStreamError.malformed }
        lastSent += 1
        return Data(bytes)
    }

    public mutating func encode(_ event: DeskEvent) throws -> Data {
        guard lastSent < .max else { throw InputStreamError.exhausted }
        var raw = event.raw
        raw.struct_size = MemoryLayout<gm_desk_message>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
        raw.sequence = lastSent + 1
        var bytes = [UInt8](repeating: 0, count: Self.messageBytes)
        let status = bytes.withUnsafeMutableBufferPointer {
            gm_desk_encode_message(&raw, gm_mut_bytes(data: $0.baseAddress, size: $0.count))
        }
        guard status == GM_OK else { throw InputStreamError.malformed }
        lastSent += 1
        return Data(bytes)
    }

    /// The first byte tells the two sorts of message apart.
    public static func isDeskMessage(_ data: Data) -> Bool {
        data.first.map { (GM_INPUT_MONITOR.rawValue...GM_INPUT_PLACE.rawValue).contains(.init($0)) }
            ?? false
    }

    public mutating func decodeDesk(_ data: Data) throws -> DeskEvent {
        var raw = gm_desk_message()
        raw.struct_size = MemoryLayout<gm_desk_message>.size
        let status = [UInt8](data).withUnsafeBufferPointer {
            gm_desk_decode_message(gm_bytes(data: $0.baseAddress, size: $0.count), &raw)
        }
        guard status == GM_OK, let event = DeskEvent(raw) else { throw InputStreamError.malformed }
        guard lastReceived < .max, raw.sequence == lastReceived + 1 else {
            throw InputStreamError.outOfSequence
        }
        lastReceived = raw.sequence
        return event
    }

    public mutating func decode(_ data: Data) throws -> InputMessage {
        var raw = gm_input_message()
        raw.struct_size = MemoryLayout<gm_input_message>.size
        let status = [UInt8](data).withUnsafeBufferPointer {
            gm_input_decode_message(gm_bytes(data: $0.baseAddress, size: $0.count), &raw)
        }
        guard status == GM_OK, let event = Self.event(raw) else {
            throw InputStreamError.malformed
        }
        guard lastReceived < .max, raw.sequence == lastReceived + 1 else {
            throw InputStreamError.outOfSequence
        }
        lastReceived = raw.sequence
        return InputMessage(control: raw.control, event: event)
    }

    private static func raw(_ event: InputEvent) -> gm_input_message {
        var raw = gm_input_message()
        func setTotals(_ totals: InputTotals) {
            raw.total_x = totals.x
            raw.total_y = totals.y
        }
        func setKind(_ kind: gm_input_kind) { raw.kind = UInt32(kind.rawValue) }
        switch event {
        case .enter(let edge, let monitor, let position):
            setKind(GM_INPUT_ENTER)
            raw.monitor = monitor
            raw.state = edge.rawValue
            raw.code = UInt32(position)
        case .accept:
            setKind(GM_INPUT_ACCEPT)
        case .refuse(let reason):
            setKind(GM_INPUT_REFUSE)
            raw.state = reason.rawValue
        case .move(let totals):
            setKind(GM_INPUT_MOVE)
            setTotals(totals)
        case .button(let button, let isDown, let totals):
            setKind(GM_INPUT_BUTTON)
            raw.state = isDown ? 1 : 0
            raw.code = button.rawValue
            setTotals(totals)
        case .wheel(let vertical, let horizontal, let isFine, let totals):
            setKind(GM_INPUT_WHEEL)
            raw.state = UInt32((isFine ? GM_INPUT_SCROLL_FINE : GM_INPUT_SCROLL_NOTCHES).rawValue)
            raw.wheel_vertical = vertical
            raw.wheel_horizontal = horizontal
            setTotals(totals)
        case .key(let usagePage, let usage, let isDown):
            setKind(GM_INPUT_KEY)
            raw.state = isDown ? 1 : 0
            raw.code = usage
            raw.usage_page = usagePage
        case .leave(let reason):
            setKind(GM_INPUT_LEAVE)
            switch reason {
            case .edge(let edge, let monitor, let position):
                raw.state = 1
                raw.edge = edge.rawValue
                raw.monitor = monitor
                raw.code = UInt32(position)
            case .shortcut: raw.state = 2
            case .localInput: raw.state = 3
            case .permission: raw.state = 4
            case .locked: raw.state = 5
            case .tooLate: raw.state = 6
            case .ending: raw.state = 7
            }
        case .alive(let microseconds):
            setKind(GM_INPUT_ALIVE)
            raw.time_us = microseconds
        case .aliveReply(let microseconds):
            setKind(GM_INPUT_ALIVE_REPLY)
            raw.time_us = microseconds
        }
        return raw
    }

    private static func event(_ raw: gm_input_message) -> InputEvent? {
        let totals = InputTotals(x: raw.total_x, y: raw.total_y)
        switch raw.kind {
        case UInt32(GM_INPUT_ENTER.rawValue):
            return InputEdge(rawValue: raw.state).map {
                .enter($0, monitor: raw.monitor, position: UInt16(truncatingIfNeeded: raw.code))
            }
        case UInt32(GM_INPUT_ACCEPT.rawValue): return .accept
        case UInt32(GM_INPUT_REFUSE.rawValue):
            return InputRefusal(rawValue: raw.state).map { .refuse($0) }
        case UInt32(GM_INPUT_MOVE.rawValue): return .move(totals)
        case UInt32(GM_INPUT_BUTTON.rawValue):
            return InputButton(rawValue: raw.code).map {
                .button($0, isDown: raw.state == 1, totals)
            }
        case UInt32(GM_INPUT_WHEEL.rawValue):
            return .wheel(
                vertical: raw.wheel_vertical, horizontal: raw.wheel_horizontal,
                isFine: raw.state == UInt32(GM_INPUT_SCROLL_FINE.rawValue), totals)
        case UInt32(GM_INPUT_KEY.rawValue):
            return .key(usagePage: raw.usage_page, usage: raw.code, isDown: raw.state == 1)
        case UInt32(GM_INPUT_LEAVE.rawValue):
            switch raw.state {
            case 1:
                return InputEdge(rawValue: raw.edge).map {
                    .leave(.edge(
                        $0, monitor: raw.monitor, position: UInt16(truncatingIfNeeded: raw.code)))
                }
            case 2: return .leave(.shortcut)
            case 3: return .leave(.localInput)
            case 4: return .leave(.permission)
            case 5: return .leave(.locked)
            case 6: return .leave(.tooLate)
            case 7: return .leave(.ending)
            default: return nil
            }
        case UInt32(GM_INPUT_ALIVE.rawValue): return .alive(microseconds: raw.time_us)
        case UInt32(GM_INPUT_ALIVE_REPLY.rawValue):
            return .aliveReply(microseconds: raw.time_us)
        default: return nil
        }
    }
}

/// The first message on an input connection.
public struct InputAttach: Equatable, Sendable {
    public let sessionID: Data
    public let streamID: UInt32
    /// A secret. Never log it.
    public let token: Data

    public init(sessionID: Data, streamID: UInt32, token: Data) {
        (self.sessionID, self.streamID, self.token) = (sessionID, streamID, token)
    }
}

extension ProtocolCore {
    public static let inputAttachLength = Int(GM_INPUT_ATTACH_BYTES)

    /// What this end sends first on an input connection that it opened.
    public static func encode(_ attach: InputAttach) throws -> Data {
        var raw = gm_input_attach()
        raw.struct_size = MemoryLayout<gm_input_attach>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
        raw.stream_id = attach.streamID
        try setFixedBytes(&raw.session_id, to: attach.sessionID)
        try setFixedBytes(&raw.token, to: attach.token)
        var output = [UInt8](repeating: 0, count: inputAttachLength)
        let status = output.withUnsafeMutableBufferPointer {
            gm_input_encode_attach(&raw, gm_mut_bytes(data: $0.baseAddress, size: $0.count))
        }
        try requireOK(status, operation: "gm_input_encode_attach")
        return Data(output)
    }

    public static func parseInputAttach(_ data: Data) throws -> InputAttach {
        var raw = gm_input_attach()
        raw.struct_size = MemoryLayout<gm_input_attach>.size
        let status = [UInt8](data).withUnsafeBufferPointer {
            gm_input_decode_attach(gm_bytes(data: $0.baseAddress, size: $0.count), &raw)
        }
        try requireOK(status, operation: "gm_input_decode_attach")
        return InputAttach(
            sessionID: withUnsafeBytes(of: raw.session_id) { Data($0) }, streamID: raw.stream_id,
            token: withUnsafeBytes(of: raw.token) { Data($0) })
    }
}
