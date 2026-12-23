import Foundation
import GhostMediaCore

/// One monitor of either computer.
public struct DeskMonitor: Equatable, Sendable, Codable {
    /// Nonzero, and the same after a restart.
    public var id: UInt32
    public var isMain: Bool
    /// In its computer's own pointer coordinates.
    public var x, y: Int32
    public var width, height: UInt32
    public var pixelWidth, pixelHeight: UInt32

    public init(
        id: UInt32, isMain: Bool, x: Int32, y: Int32, width: UInt32, height: UInt32,
        pixelWidth: UInt32, pixelHeight: UInt32
    ) {
        (self.id, self.isMain, self.x, self.y) = (id, isMain, x, y)
        (self.width, self.height) = (width, height)
        (self.pixelWidth, self.pixelHeight) = (pixelWidth, pixelHeight)
    }

    var raw: gm_monitor {
        gm_monitor(
            id: id, main: isMain ? 1 : 0, x: x, y: y, width: width, height: height,
            pixel_width: pixelWidth, pixel_height: pixelHeight)
    }
    init(_ raw: gm_monitor) {
        self.init(
            id: raw.id, isMain: raw.main == 1, x: raw.x, y: raw.y, width: raw.width,
            height: raw.height, pixelWidth: raw.pixel_width, pixelHeight: raw.pixel_height)
    }
}

/// How two computers stand: the other one's monitor touches that edge of this one's.
public struct DeskPlace: Equatable, Sendable, Codable {
    /// The higher one counts. 0 was never set by a user.
    public var revision: UInt32
    public var edge: InputEdge
    public var monitor, otherMonitor: UInt32
    /// From the top or left end of the edge to that of the other monitor, in real pixels.
    public var offset: Int32

    public init(
        revision: UInt32, edge: InputEdge, monitor: UInt32, otherMonitor: UInt32, offset: Int32
    ) {
        (self.revision, self.edge, self.offset) = (revision, edge, offset)
        (self.monitor, self.otherMonitor) = (monitor, otherMonitor)
    }

    var raw: gm_desk_place {
        gm_desk_place(
            revision: revision, edge: edge.rawValue, monitor: monitor,
            other_monitor: otherMonitor, offset: offset)
    }
    init?(_ raw: gm_desk_place) {
        guard let edge = InputEdge(rawValue: raw.edge) else { return nil }
        self.init(
            revision: raw.revision, edge: edge, monitor: raw.monitor,
            otherMonitor: raw.other_monitor, offset: raw.offset)
    }

    /// The same, described from the other computer.
    public func flipped() throws -> DeskPlace {
        var own = raw, other = gm_desk_place()
        guard gm_desk_flip_place(&own, &other) == GM_OK, let place = DeskPlace(other) else {
            throw InputStreamError.malformed
        }
        return place
    }
}

/// A part of a monitor's edge, with both ends included.
public struct DeskEdgePart: Equatable, Sendable {
    public var monitor: UInt32
    public var edge: InputEdge
    public var range: ClosedRange<UInt16>

    public init(monitor: UInt32, edge: InputEdge, range: ClosedRange<UInt16> = 0...UInt16.max) {
        (self.monitor, self.edge, self.range) = (monitor, edge, range)
    }

    init?(monitor: UInt32, edge: UInt32, first: UInt32, last: UInt32) {
        guard let edge = InputEdge(rawValue: edge), let first = UInt16(exactly: first),
            let last = UInt16(exactly: last), first <= last
        else { return nil }
        self.init(monitor: monitor, edge: edge, range: first...last)
    }
}

public struct DeskRect: Equatable, Sendable {
    public let x, y: Int32
    public let width, height: UInt32
}

/// The ways from one computer to the other.
public struct DeskCrossings: @unchecked Sendable {  // Plain numbers from C.
    fileprivate let raw: [gm_desk_crossing]

    /// Where the pointer arrives when it leaves there, or nil at a wall.
    public func beyond(
        monitor: UInt32, edge: InputEdge, position: UInt16
    ) -> (edge: InputEdge, monitor: UInt32, position: UInt16)? {
        var arrival = gm_desk_arrival()
        guard gm_desk_cross(
            raw, raw.count, monitor, edge.rawValue, UInt32(position), &arrival) == GM_OK,
            arrival.monitor != 0, let edge = InputEdge(rawValue: arrival.edge)
        else { return nil }
        return (edge, arrival.monitor, UInt16(clamping: arrival.position))
    }
}

/// What the computers tell each other about the desk. `number` counts from 1 in its list.
public enum DeskEvent: Equatable, Sendable {
    case monitor(DeskMonitor, number: Int, count: Int)
    /// A way out of the receiver's monitors. Nil is an empty list.
    case exit(DeskEdgePart?, number: Int, count: Int)
    /// Described from the sender. Nil if it was never placed.
    case place(DeskPlace?)
}

/// The monitors of two computers and how they stand. The shared code does the geometry, so
/// both computers get the same answer.
public struct Desk: Equatable, Sendable {
    public let own, other: [DeskMonitor]
    public let place: DeskPlace

    /// Throws for a list that cannot be used.
    public init(own: [DeskMonitor], other: [DeskMonitor], place: DeskPlace) throws {
        try Self.validate(own)
        try Self.validate(other)
        (self.own, self.other, self.place) = (own, other, place)
    }

    public static func validate(_ monitors: [DeskMonitor]) throws {
        let raw = monitors.map(\.raw)
        guard gm_desk_validate_monitors(raw, raw.count) == GM_OK else {
            throw InputStreamError.malformed
        }
    }

    /// Where the other computer stands until a user moves it.
    public static func defaultPlace(
        own: [DeskMonitor], other: [DeskMonitor], ownIsClient: Bool
    ) throws -> DeskPlace {
        var place = gm_desk_place()
        guard gm_desk_default_place(
            own.map(\.raw), own.count, other.map(\.raw), other.count, ownIsClient ? 1 : 0, &place)
            == GM_OK, let result = DeskPlace(place)
        else { throw InputStreamError.malformed }
        return result
    }

    /// One rectangle for each monitor, in the order of the lists and in real pixels.
    public func layout() throws -> (own: [DeskRect], other: [DeskRect]) {
        var place = place.raw
        var ownRects = [gm_desk_rect](repeating: gm_desk_rect(), count: own.count)
        var otherRects = [gm_desk_rect](repeating: gm_desk_rect(), count: other.count)
        guard gm_desk_layout(
            own.map(\.raw), own.count, other.map(\.raw), other.count, &place, &ownRects,
            &otherRects) == GM_OK
        else { throw InputStreamError.malformed }
        func rect(_ raw: gm_desk_rect) -> DeskRect {
            DeskRect(x: raw.x, y: raw.y, width: raw.width, height: raw.height)
        }
        return (ownRects.map(rect), otherRects.map(rect))
    }

    /// The place nearest to where the user let go of the other computer. x and y are the top
    /// left of all its monitors, in the coordinates of `layout`.
    public func dropped(x: Int32, y: Int32, revision: UInt32) throws -> DeskPlace {
        var place = gm_desk_place()
        guard gm_desk_drop(
            own.map(\.raw), own.count, other.map(\.raw), other.count, x, y, revision, &place)
            == GM_OK, let result = DeskPlace(place)
        else { throw InputStreamError.malformed }
        return result
    }

    /// Every way from this computer to the other, or back.
    public func crossings(back: Bool = false) throws -> DeskCrossings {
        var place = try (back ? self.place.flipped() : self.place).raw
        let (from, to) = back ? (other, own) : (own, other)
        var count = 0
        var crossings = [gm_desk_crossing](
            repeating: gm_desk_crossing(), count: Int(GM_MAX_DESK_EXITS))
        guard gm_desk_crossings(
            from.map(\.raw), from.count, to.map(\.raw), to.count, &place, &crossings,
            crossings.count, &count) == GM_OK
        else { throw InputStreamError.malformed }
        return DeskCrossings(raw: Array(crossings.prefix(count)))
    }

    /// The parts of this computer's edges that lead to the other.
    public func exits() throws -> [DeskEdgePart] {
        var place = place.raw
        var count = 0
        var crossings = [gm_desk_crossing](
            repeating: gm_desk_crossing(), count: Int(GM_MAX_DESK_EXITS))
        guard gm_desk_crossings(
            own.map(\.raw), own.count, other.map(\.raw), other.count, &place, &crossings,
            crossings.count, &count) == GM_OK
        else { throw InputStreamError.malformed }
        return crossings.prefix(count).compactMap {
            DeskEdgePart(monitor: $0.monitor, edge: $0.edge, first: $0.first, last: $0.last)
        }
    }
}

extension DeskEvent {
    var raw: gm_desk_message {
        var raw = gm_desk_message()
        switch self {
        case .monitor(let monitor, let number, let count):
            raw.kind = UInt32(GM_INPUT_MONITOR.rawValue)
            (raw.number, raw.count) = (UInt32(number), UInt32(count))
            raw.monitor = monitor.raw
        case .exit(let part, let number, let count):
            raw.kind = UInt32(GM_INPUT_EXIT.rawValue)
            (raw.number, raw.count) = (UInt32(number), UInt32(count))
            if let part {
                raw.exit = gm_desk_exit(
                    edge: part.edge.rawValue, monitor: part.monitor,
                    first: UInt32(part.range.lowerBound), last: UInt32(part.range.upperBound))
            }
        case .place(let place):
            raw.kind = UInt32(GM_INPUT_PLACE.rawValue)
            if let place { raw.place = place.raw }
        }
        return raw
    }

    init?(_ raw: gm_desk_message) {
        let (number, count) = (Int(raw.number), Int(raw.count))
        switch raw.kind {
        case UInt32(GM_INPUT_MONITOR.rawValue):
            self = .monitor(DeskMonitor(raw.monitor), number: number, count: count)
        case UInt32(GM_INPUT_EXIT.rawValue):
            guard count > 0 else {
                self = .exit(nil, number: 0, count: 0)
                return
            }
            guard let part = DeskEdgePart(
                monitor: raw.exit.monitor, edge: raw.exit.edge, first: raw.exit.first,
                last: raw.exit.last)
            else { return nil }
            self = .exit(part, number: number, count: count)
        case UInt32(GM_INPUT_PLACE.rawValue):
            guard raw.place.edge != 0 else {
                self = .place(nil)
                return
            }
            guard let place = DeskPlace(raw.place) else { return nil }
            self = .place(place)
        default: return nil
        }
    }
}
