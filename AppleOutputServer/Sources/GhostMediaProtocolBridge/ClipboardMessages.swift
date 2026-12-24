import Foundation
import GhostMediaCore

public enum ClipboardFormat: UInt32, CaseIterable, Sendable {
    case text = 1, png
}

public enum ClipboardRefusal: UInt32, Sendable {
    case changed = 1, permission, tooBig, unavailable, notSmall
}

/// `change` is the offer that a message is about.
public enum ClipboardMessage: Equatable, Sendable {
    /// `seen` is the highest offer received from the other computer, used or not.
    case offer(change: UInt32, seen: UInt32, Set<ClipboardFormat>)
    case request(change: UInt32, ClipboardFormat, onlyIfSmall: Bool)
    case data(change: UInt32, ClipboardFormat, Data, isLast: Bool)
    case refuse(change: UInt32, ClipboardFormat, ClipboardRefusal)
    case cancel(change: UInt32, ClipboardFormat)
}

/// The first message on a clipboard connection.
public struct ClipboardAttach: Equatable, Sendable {
    public let sessionID: Data
    public let streamID: UInt32
    /// A secret. Never log it.
    public let token: Data

    public init(sessionID: Data, streamID: UInt32, token: Data) {
        (self.sessionID, self.streamID, self.token) = (sessionID, streamID, token)
    }
}

public enum ClipboardLimits {
    public static let headerBytes = Int(GM_CLIPBOARD_HEADER_BYTES)
    public static let attachBytes = Int(GM_CLIPBOARD_ATTACH_BYTES)
    public static let partBytes = Int(GM_CLIPBOARD_MAX_PART_BYTES)
    public static let smallTextBytes = Int(GM_CLIPBOARD_SMALL_TEXT_BYTES)

    public static func maximumBytes(_ format: ClipboardFormat) -> Int {
        switch format {
        case .text: Int(GM_CLIPBOARD_MAX_TEXT_BYTES)
        case .png: Int(GM_CLIPBOARD_MAX_PNG_BYTES)
        }
    }

    /// Whether whole contents keep to the rules. An image is not decoded for this.
    public static func isValid(_ data: Data, _ format: ClipboardFormat) -> Bool {
        guard data.count <= maximumBytes(format) else { return false }
        return [UInt8](data).withUnsafeBufferPointer {
            let bytes = gm_bytes(data: $0.baseAddress, size: $0.count)
            switch format {
            case .text: return gm_clipboard_validate_text(bytes) == GM_OK
            case .png:
                var width: UInt32 = 0, height: UInt32 = 0
                return gm_clipboard_png_size(bytes, &width, &height) == GM_OK
            }
        }
    }
}

/// A decoded header, whose payload has still to arrive.
public struct ClipboardHeader {
    fileprivate let raw: gm_clipboard_header
    public var payloadBytes: Int { Int(raw.length) }

    /// Throws for anything that the rules do not allow. Then close the connection.
    public init(_ data: Data) throws {
        var raw = gm_clipboard_header()
        raw.struct_size = MemoryLayout<gm_clipboard_header>.size
        let status = [UInt8](data).withUnsafeBufferPointer {
            gm_clipboard_decode_header(gm_bytes(data: $0.baseAddress, size: $0.count), &raw)
        }
        guard status == GM_OK else { throw InputStreamError.malformed }
        self.raw = raw
    }
}

extension ClipboardMessage {
    public init(_ header: ClipboardHeader, payload: Data) throws {
        let raw = header.raw
        guard payload.count == header.payloadBytes else { throw InputStreamError.malformed }
        if raw.type == UInt32(GM_CLIPBOARD_OFFER.rawValue) {
            var formats: UInt32 = 0
            let status = [UInt8](payload).withUnsafeBufferPointer {
                gm_clipboard_decode_formats(gm_bytes(data: $0.baseAddress, size: $0.count), &formats)
            }
            guard status == GM_OK else { throw InputStreamError.malformed }
            self = .offer(
                change: raw.change, seen: raw.seen,
                Set(ClipboardFormat.allCases.filter { formats & (1 << $0.rawValue) != 0 }))
            return
        }
        guard let format = ClipboardFormat(rawValue: raw.format) else {
            throw InputStreamError.malformed
        }
        func has(_ flag: gm_clipboard_flag) -> Bool { raw.flags & UInt32(flag.rawValue) != 0 }
        switch raw.type {
        case UInt32(GM_CLIPBOARD_REQUEST.rawValue):
            self = .request(change: raw.change, format, onlyIfSmall: has(GM_CLIPBOARD_ONLY_IF_SMALL))
        case UInt32(GM_CLIPBOARD_DATA.rawValue):
            self = .data(change: raw.change, format, payload, isLast: has(GM_CLIPBOARD_LAST))
        case UInt32(GM_CLIPBOARD_REFUSE.rawValue):
            guard let reason = ClipboardRefusal(rawValue: raw.reason) else {
                throw InputStreamError.malformed
            }
            self = .refuse(change: raw.change, format, reason)
        case UInt32(GM_CLIPBOARD_CANCEL.rawValue):
            self = .cancel(change: raw.change, format)
        default: throw InputStreamError.malformed
        }
    }

    /// The header and the payload.
    public func encoded() throws -> Data {
        var raw = gm_clipboard_header()
        raw.struct_size = MemoryLayout<gm_clipboard_header>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
        var payload = Data()
        func set(_ type: gm_clipboard_type, _ change: UInt32, _ format: ClipboardFormat? = nil) {
            raw.type = UInt32(type.rawValue)
            raw.change = change
            raw.format = format?.rawValue ?? 0
        }
        switch self {
        case .offer(let change, let seen, let formats):
            set(GM_CLIPBOARD_OFFER, change)
            raw.seen = seen
            payload = Data(formats.map { UInt8($0.rawValue) }.sorted())
        case .request(let change, let format, let onlyIfSmall):
            set(GM_CLIPBOARD_REQUEST, change, format)
            raw.flags = onlyIfSmall ? UInt32(GM_CLIPBOARD_ONLY_IF_SMALL.rawValue) : 0
        case .data(let change, let format, let part, let isLast):
            set(GM_CLIPBOARD_DATA, change, format)
            raw.flags = isLast ? UInt32(GM_CLIPBOARD_LAST.rawValue) : 0
            payload = part
        case .refuse(let change, let format, let reason):
            set(GM_CLIPBOARD_REFUSE, change, format)
            raw.reason = reason.rawValue
        case .cancel(let change, let format):
            set(GM_CLIPBOARD_CANCEL, change, format)
        }
        raw.length = UInt32(payload.count)
        var bytes = [UInt8](repeating: 0, count: ClipboardLimits.headerBytes)
        let status = bytes.withUnsafeMutableBufferPointer {
            gm_clipboard_encode_header(&raw, gm_mut_bytes(data: $0.baseAddress, size: $0.count))
        }
        guard status == GM_OK else { throw InputStreamError.malformed }
        return Data(bytes) + payload
    }
}

extension ProtocolCore {
    /// What this end sends first on a clipboard connection that it opened.
    public static func encode(_ attach: ClipboardAttach) throws -> Data {
        var raw = gm_clipboard_attach()
        raw.struct_size = MemoryLayout<gm_clipboard_attach>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
        raw.stream_id = attach.streamID
        try setFixedBytes(&raw.session_id, to: attach.sessionID)
        try setFixedBytes(&raw.token, to: attach.token)
        var output = [UInt8](repeating: 0, count: ClipboardLimits.attachBytes)
        let status = output.withUnsafeMutableBufferPointer {
            gm_clipboard_encode_attach(&raw, gm_mut_bytes(data: $0.baseAddress, size: $0.count))
        }
        try requireOK(status, operation: "gm_clipboard_encode_attach")
        return Data(output)
    }

    public static func parseClipboardAttach(_ data: Data) throws -> ClipboardAttach {
        var raw = gm_clipboard_attach()
        raw.struct_size = MemoryLayout<gm_clipboard_attach>.size
        let status = [UInt8](data).withUnsafeBufferPointer {
            gm_clipboard_decode_attach(gm_bytes(data: $0.baseAddress, size: $0.count), &raw)
        }
        try requireOK(status, operation: "gm_clipboard_decode_attach")
        return ClipboardAttach(
            sessionID: withUnsafeBytes(of: raw.session_id) { Data($0) }, streamID: raw.stream_id,
            token: withUnsafeBytes(of: raw.token) { Data($0) })
    }
}
