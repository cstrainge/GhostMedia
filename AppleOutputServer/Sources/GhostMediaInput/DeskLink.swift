import GhostMediaProtocolBridge

/// Keeps this computer's idea of the desk the same as its peer's. It outlives a connection, so
/// that the desk can be shown and changed while the peer is away. It says what to send; it
/// does no input or output itself.
public struct DeskLink: Sendable {
    public private(set) var own: [DeskMonitor]
    /// The last whole list from the peer, or empty. Save it with the place.
    public private(set) var other: [DeskMonitor]
    /// What a user set, on either computer. Save it whenever it changes.
    public private(set) var saved: DeskPlace?
    /// The ways out of this computer while the peer controls it. The peer decides them.
    public private(set) var exits: [DeskEdgePart] = []

    private var isClient: Bool
    private var hasSentPlace = false
    private var sentExits: [DeskEdgePart]?
    private var pendingMonitors: [DeskMonitor] = []
    private var pendingExits: [DeskEdgePart] = []

    /// `saved` is described from this computer. `other` is what the peer had last time.
    public init(own: [DeskMonitor], other: [DeskMonitor] = [], saved: DeskPlace?, isClient: Bool) {
        (self.own, self.other, self.saved, self.isClient) = (own, other, saved, isClient)
    }

    /// The peer's list has arrived over this connection.
    public var isInStep: Bool { hasSentPlace }

    /// Nil until both lists are known.
    public var desk: Desk? {
        guard !other.isEmpty else { return nil }
        let place = try? saved
            ?? Desk.defaultPlace(own: own, other: other, ownIsClient: isClient)
        return place.flatMap { try? Desk(own: own, other: other, place: $0) }
    }

    /// Call when a connection starts, and send what it returns first.
    public mutating func begin(isClient: Bool) -> [DeskEvent] {
        self.isClient = isClient
        end()
        return list(own)
    }

    /// Call when the connection ends.
    public mutating func end() {
        (hasSentPlace, sentExits) = (false, nil)
        (pendingMonitors, pendingExits, exits) = ([], [], [])
    }

    /// Call whenever this computer's monitors may have changed.
    public mutating func monitorsChanged(to monitors: [DeskMonitor]) -> [DeskEvent] {
        // Nothing useful can be said while every monitor is off.
        guard monitors != own, (try? Desk.validate(monitors)) != nil else { return [] }
        own = monitors
        return list(own) + newExits()
    }

    /// Throws if the peer broke the rules. Then close the connection.
    public mutating func receive(_ event: DeskEvent) throws -> [DeskEvent] {
        switch event {
        case .monitor(let monitor, let number, let count):
            try Self.append(monitor, number, of: count, to: &pendingMonitors)
            guard number == count else { return [] }
            try Desk.validate(pendingMonitors)
            other = pendingMonitors
            guard !hasSentPlace else { return newExits() }
            hasSentPlace = true
            return [.place(saved)] + newExits()
        case .exit(nil, _, _):
            (exits, pendingExits) = ([], [])
        case .exit(let part?, let number, let count):
            try Self.append(part, number, of: count, to: &pendingExits)
            if number == count { exits = pendingExits }
        case .place(nil):
            break
        case .place(let place?):
            // A place that nobody set is only the default, which both sides know.
            let theirs = try place.flipped()
            let mine = saved?.revision ?? 0
            if theirs.revision > mine || (theirs.revision == mine && mine > 0 && !isClient) {
                saved = theirs
                return newExits()
            }
        }
        return []
    }

    /// The user let go of the other computer there, in the coordinates of `Desk.layout`.
    public mutating func drop(x: Int32, y: Int32) -> [DeskEvent] {
        let last = saved?.revision ?? 0
        guard let desk, let place = try? desk.dropped(
            x: x, y: y, revision: last == .max ? last : last + 1)
        else { return [] }
        saved = place
        // Before the lists are complete the peer gets it with the first place.
        return hasSentPlace ? [.place(place)] + newExits() : []
    }

    /// The peer's edges that lead here. Without them it knows no way back while it is controlled.
    private mutating func newExits() -> [DeskEvent] {
        guard hasSentPlace, let exits = try? desk?.exits(back: true), exits != sentExits else {
            return []
        }
        sentExits = exits
        guard !exits.isEmpty else { return [.exit(nil, number: 0, count: 0)] }
        return exits.enumerated().map {
            .exit($0.element, number: $0.offset + 1, count: exits.count)
        }
    }

    private func list(_ monitors: [DeskMonitor]) -> [DeskEvent] {
        monitors.enumerated().map {
            .monitor($0.element, number: $0.offset + 1, count: monitors.count)
        }
    }

    private static func append<Item>(
        _ item: Item, _ number: Int, of count: Int, to list: inout [Item]
    ) throws {
        if number == 1 { list = [] }
        guard number == list.count + 1, number <= count else { throw InputStreamError.malformed }
        list.append(item)
    }
}

extension MacMonitor {
    /// As the peer is told. Call with the list from `current()`, whose first one is the main one.
    public static func desk(_ monitors: [MacMonitor]) -> [DeskMonitor] {
        monitors.enumerated().map { index, monitor in
            DeskMonitor(
                id: monitor.id, isMain: index == 0, x: Int32(monitor.frame.minX.rounded()),
                y: Int32(monitor.frame.minY.rounded()),
                width: UInt32(monitor.frame.width.rounded()),
                height: UInt32(monitor.frame.height.rounded()),
                pixelWidth: UInt32(monitor.pixels.width), pixelHeight: UInt32(monitor.pixels.height))
        }
    }
}
