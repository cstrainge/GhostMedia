import CoreGraphics
import GhostMediaProtocolBridge

/// Where this Mac's edges lead, and where the pointer comes home.
struct SourceDesk {
    /// Points from an edge at which the pointer counts as clear of it.
    static let clearDistance: CGFloat = 60
    static let homeInset: CGFloat = 40

    private let layout: ScreenLayout
    private let out, back: DeskCrossings
    private let monitors: [UInt32]

    init?(_ desk: Desk) {
        guard let layout = ScreenLayout(monitors: desk.own.map {
            ($0.id, CGRect(x: Double($0.x), y: Double($0.y), width: Double($0.width), height: Double($0.height)))
        }), let out = try? desk.crossings(), let back = try? desk.crossings(back: true)
        else { return nil }
        (self.layout, self.out, self.back) = (layout, out, back)
        monitors = desk.own.map(\.id)
    }

    /// The movement decides between two edges in a corner.
    func pointer(at point: CGPoint, moving movement: CGVector, mayCross: Bool) -> InputSource.Pointer {
        var pointer = InputSource.Pointer(isClear: true, mayCross: mayCross)
        for monitor in monitors {
            for edge in InputEdge.allCases {
                let part = DeskEdgePart(monitor: monitor, edge: edge)
                guard let distance = layout.distance(from: point, to: part),
                    distance < Self.clearDistance,
                    let to = out.beyond(
                        monitor: monitor, edge: edge, position: layout.position(of: point, along: part))
                else { continue }
                pointer.isClear = false
                let isAcross = edge == .left || edge == .right
                let isAlongMovement = isAcross == (abs(movement.dx) >= abs(movement.dy))
                if distance < 1, pointer.exit == nil || isAlongMovement {
                    pointer.exit = (
                        edge, InputArrival(edge: to.edge, monitor: to.monitor, position: to.position))
                }
            }
        }
        return pointer
    }

    /// Where the pointer comes in after leaving the other computer there.
    func home(from left: InputArrival) -> CGPoint? {
        back.beyond(monitor: left.monitor, edge: left.edge, position: left.position).map {
            layout.arrival(
                on: $0.monitor, through: $0.edge, position: $0.position, inset: Self.homeInset)
        }
    }

    /// Out of the way while the pointer is hidden, far from every edge and corner.
    func parkingPlace(near point: CGPoint) -> CGPoint {
        let screen = layout.nearestScreen(to: point)
        return CGPoint(x: screen.midX.rounded(), y: screen.midY.rounded())
    }

    /// The same place, a little inside the screen.
    func inside(_ point: CGPoint) -> CGPoint {
        let screen = layout.nearestScreen(to: point)
        let inset = min(Self.homeInset, screen.width / 2, screen.height / 2)
        let inner = screen.insetBy(dx: inset, dy: inset)
        return CGPoint(
            x: min(max(point.x, inner.minX), inner.maxX), y: min(max(point.y, inner.minY), inner.maxY))
    }
}
