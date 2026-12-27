import CoreGraphics
import Foundation
import GhostMediaProtocolBridge

/// The group as the routing screen shows it, like the one on Windows: a card for each computer,
/// with what it sends on the left and what it receives on the right, and a line for each
/// connection. The clipboard goes both ways, so it is there once, on the left.
struct RoutePicture: Equatable {
    struct Port: Equatable, Identifiable {
        var port: RouteRules.Port
        var label: String
        /// Of this end alone.
        var condition: RouteRules.Condition
        var isLeft: Bool
        var id: RouteRules.Port { port }
    }

    struct Line: Equatable {
        /// All that end when the user disconnects it.
        var routes: [GroupRoute]
        var from: RouteRules.Port
        var to: RouteRules.Port
        var condition: RouteRules.Condition
        /// All of it in words.
        var text: String
        var goesBothWays: Bool { from.kind == .clipboard }
    }

    let status: RoutingStatus
    private(set) var ports: [Port] = []
    private(set) var lines: [Line] = []

    init(_ status: RoutingStatus) {
        self.status = status
        for member in status.rules.group.members.indices { addPorts(UInt32(member)) }
        addLines()
    }

    func name(_ member: UInt32) -> String { status.rules.group.members[Int(member)].label }
    /// This computer first.
    var order: [UInt32] {
        [status.own] + status.rules.group.members.indices.map(UInt32.init).filter { $0 != status.own }
    }

    func title(_ member: UInt32) -> String {
        name(member) + (member == status.own ? "  (this computer)" : "")
            + (status.rules.group.members[Int(member)].role == .hub ? "  •  hub" : "")
            + (status.rules.known[Int(member)].isReached ? "" : "  •  away")
    }

    // MARK: What there is

    private mutating func addPorts(_ member: UInt32) {
        let known = status.rules.known[Int(member)]
        func add(_ port: RouteRules.Port, _ label: String, _ state: MemberDevice.State?, _ isLeft: Bool) {
            ports.append(Port(port: port, label: label, condition: Self.condition(known, state), isLeft: isLeft))
        }
        for kind in [DeviceKind.sound, .microphone, .camera] {
            for device in known.list?.devices ?? [] where device.kind == kind {
                add(.init(member: member, kind: kind, part: device.part, device: device.id), device.label,
                    device.state, device.part == .provides)
            }
        }
        add(.init(member: member, kind: .input, part: .provides), "Mouse and keyboard", .ready, true)
        add(.init(member: member, kind: .input, part: .uses), "Mouse and keyboard", known.list?.input, false)
        add(.init(member: member, kind: .clipboard, part: nil), "Clipboard (both ways)", known.list?.clipboard, true)
    }

    private static func condition(_ known: RouteRules.Known, _ state: MemberDevice.State?) -> RouteRules.Condition {
        guard known.isReached else { return .away }
        guard known.list != nil else { return .unknown }
        switch state {
        case .ready: return .ready
        case .stopped: return .stopped
        case .notPermitted: return .notPermitted
        case .missing, nil: return .missing
        }
    }

    /// A device that only a route knows, because its computer is away or has lost it, gets a
    /// port too.
    private mutating func port(_ wanted: RouteRules.Port) -> Port {
        if let port = ports.first(where: { $0.port == wanted }) { return port }
        let made = Port(
            port: wanted, label: Self.name(of: wanted.kind),
            condition: Self.condition(status.rules.known[Int(wanted.member)], nil), isLeft: wanted.part == .provides)
        ports.append(made)
        return made
    }

    private static func name(of kind: DeviceKind) -> String {
        switch kind {
        case .sound: "Sound"
        case .microphone: "Microphone"
        case .camera: "Camera"
        case .input: "Mouse and keyboard"
        case .clipboard: "Clipboard"
        case .screen: "Screen"
        }
    }

    private func inWords(_ condition: RouteRules.Condition, _ member: UInt32?) -> String {
        let name = member.map(name) ?? "the other computer"
        return switch condition {
        case .ready: "ready"
        case .stopped: "stopped on \(name)"
        case .notPermitted: "needs a permission on \(name)"
        case .missing: "the device is missing on \(name)"
        case .unknown: "waiting for \(name)"
        case .away: "\(name) is away"
        }
    }

    private mutating func addLines() {
        let rules = status.rules
        func condition(_ route: GroupRoute) -> (condition: RouteRules.Condition, member: UInt32?) {
            (try? rules.condition(of: route)) ?? (.unknown, nil)
        }
        for route in rules.group.routes where route.kind != .clipboard {
            let from = port(.init(member: route.from, kind: route.kind, part: .provides, device: route.fromDevice))
            let to = port(.init(member: route.to, kind: route.kind, part: .uses, device: route.toDevice))
            let now = condition(route)
            let ends = route.kind == .input
                ? "\(name(route.from)) controls \(name(route.to))"
                : "\(name(route.from)), \(from.label), to \(name(route.to)), \(to.label)"
            lines.append(Line(
                routes: [route], from: from.port, to: to.port, condition: now.condition,
                text: "\(Self.name(of: route.kind)): \(ends) (\(inWords(now.condition, now.member)))"))
        }
        // All computers that share their clipboard have the same one. The picture joins one to
        // each of the others: this computer, or one that is there, so that a computer that is
        // away hides nothing.
        let sharing = rules.group.routes.filter { $0.kind == .clipboard }
        func isNearer(_ route: GroupRoute) -> Int {
            route.from == status.own ? 0 : rules.known[Int(route.from)].isReached ? 1 : 2
        }
        guard let center = sharing.min(by: { isNearer($0) < isNearer($1) }) else { return }
        for route in sharing where route != center {
            let (here, there) = (condition(center), condition(route))
            let now = here.condition >= there.condition ? here : there
            lines.append(Line(
                // One alone shares with nobody.
                routes: sharing.count == 2 ? [route, center] : [route],
                from: .init(member: center.from, kind: .clipboard, part: nil),
                to: .init(member: route.from, kind: .clipboard, part: nil), condition: now.condition,
                text: "Clipboard: \(name(center.from)) and \(name(route.from)) "
                    + "(\(inWords(now.condition, now.member)))"))
        }
    }

    // MARK: Where it is

    struct Layout: Equatable {
        var cards: [(member: UInt32, area: CGRect)] = []
        var areas: [RouteRules.Port: CGRect] = [:]
        var height: CGFloat = 0
        static func == (a: Self, b: Self) -> Bool {
            a.areas == b.areas && a.height == b.height && a.cards.map(\.area) == b.cards.map(\.area)
        }
    }

    func layout(width: CGFloat) -> Layout {
        let (margin, inside, row, pill): (CGFloat, CGFloat, CGFloat, CGFloat) = (4, 14, 32, 25)
        let column = min(max((width - 2 * margin - 2 * inside - 120) / 2, 100), 280)
        var result = Layout()
        var top: CGFloat = 4
        for member in order {
            let first = top + 58  // Below its name and the two headings.
            var (left, right) = (0, 0)
            for port in ports where port.port.member == member {
                let place = port.isLeft ? left : right
                if port.isLeft { left += 1 } else { right += 1 }
                result.areas[port.port] = CGRect(
                    x: port.isLeft ? margin + inside : width - margin - inside - column,
                    y: first + row * CGFloat(place), width: column, height: pill)
            }
            let bottom = first + row * CGFloat(max(left, right)) + 6
            result.cards.append((member, CGRect(x: margin, y: top, width: width - 2 * margin, height: bottom - top)))
            top = bottom + 12
        }
        result.height = top - 8
        return result
    }

    /// Where the lines of a port begin.
    func end(of port: RouteRules.Port, in layout: Layout) -> CGPoint {
        let area = layout.areas[port] ?? .zero
        return CGPoint(x: isLeft(port) ? area.maxX : area.minX, y: area.midY)
    }
    func isLeft(_ port: RouteRules.Port) -> Bool { port.part != .uses }

    /// The four points of a Bezier curve. Between two clipboards it bends around like a bracket.
    func curve(_ line: Line, in layout: Layout) -> [CGPoint] {
        let (from, to) = (end(of: line.from, in: layout), end(of: line.to, in: layout))
        let reach = max(abs(to.x - from.x) / 2, line.goesBothWays ? 90 : 30)
        return [
            from, CGPoint(x: from.x + reach, y: from.y),
            CGPoint(x: line.goesBothWays ? to.x + reach : to.x - reach, y: to.y), to,
        ]
    }

    /// The nearest line within reach of the mouse.
    func port(at point: CGPoint, in layout: Layout) -> RouteRules.Port? {
        // The dot stands out at the side.
        ports.first { layout.areas[$0.port]?.insetBy(dx: -8, dy: -2).contains(point) == true }?.port
    }

    /// What the user holds while dragging: the end that stays, and the line that would move.
    struct Held: Equatable {
        var fixed: RouteRules.Port
        var line: Int?
    }

    /// The chosen line comes along by the end that is touched. Otherwise a new one begins there.
    func held(at point: CGPoint, selected: Int?, in layout: Layout) -> Held? {
        if let selected, lines.indices.contains(selected) {
            let line = lines[selected]
            for (end, other) in [(line.from, line.to), (line.to, line.from)] {
                let spot = self.end(of: end, in: layout)
                if hypot(spot.x - point.x, spot.y - point.y) < 14 { return Held(fixed: other, line: selected) }
            }
        }
        return port(at: point, in: layout).map { Held(fixed: $0, line: nil) }
    }

    /// What dropping it on a port would do.
    func dropping(_ held: Held, on port: RouteRules.Port) -> (joining: RouteRules.Joining, removing: [GroupRoute]) {
        let moved = held.line.map { lines[$0].routes } ?? []
        var rules = status.rules
        rules.group = rules.group.without(moved)
        let joining = rules.joining(held.fixed, port)
        guard case .fits(_, let replaced) = joining else { return (joining, []) }
        return (joining, moved + [replaced].compactMap(\.self))
    }

    func line(at point: CGPoint, in layout: Layout) -> Int? {
        var best: (index: Int, distance: CGFloat)?
        for index in lines.indices {
            let p = curve(lines[index], in: layout)
            for step in 0...80 {
                let t = CGFloat(step) / 80, u = 1 - t
                let (a, b, c, d) = (u * u * u, 3 * u * u * t, 3 * u * t * t, t * t * t)
                let x = a * p[0].x + b * p[1].x + c * p[2].x + d * p[3].x
                let y = a * p[0].y + b * p[1].y + c * p[2].y + d * p[3].y
                let distance = hypot(point.x - x, point.y - y)
                if distance < best?.distance ?? 8 { best = (index, distance) }
            }
        }
        return best?.index
    }
}
