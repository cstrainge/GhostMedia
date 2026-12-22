import CoreGraphics
import GhostMediaProtocolBridge

/// This computer's screens, in global points with y downward.
public struct ScreenLayout: Equatable, Sendable {
    public let screens: [CGRect]

    /// List the main screen first. Returns nil without a usable screen.
    public init?(screens: [CGRect]) {
        let usable = screens.filter { $0.width >= 1 && $0.height >= 1 }
        guard !usable.isEmpty else { return nil }
        self.screens = usable
    }

    /// The screen that reaches furthest toward an edge, so nothing lies beyond it. The
    /// first one wins a tie.
    func outermost(_ edge: InputEdge) -> CGRect {
        screens.dropFirst().reduce(screens[0]) { best, screen in
            let isFurther =
                switch edge {
                case .left: screen.minX < best.minX
                case .right: screen.maxX > best.maxX
                case .top: screen.minY < best.minY
                case .bottom: screen.maxY > best.maxY
                }
            return isFurther ? screen : best
        }
    }

    /// Where the pointer arrives: well inside the edge, so that a small movement back
    /// cannot send it home.
    func arrival(through edge: InputEdge, position: UInt16, inset: CGFloat) -> CGPoint {
        let screen = outermost(edge)
        let along = CGFloat(position) / CGFloat(UInt16.max)
        let x = screen.minX + along * (screen.width - 1)
        let y = screen.minY + along * (screen.height - 1)
        let insetX = min(inset, screen.width / 2)
        let insetY = min(inset, screen.height / 2)
        return switch edge {
        case .left: CGPoint(x: screen.minX + insetX, y: y)
        case .right: CGPoint(x: screen.maxX - 1 - insetX, y: y)
        case .top: CGPoint(x: x, y: screen.minY + insetY)
        case .bottom: CGPoint(x: x, y: screen.maxY - 1 - insetY)
        }
    }

    /// How far a point is from an edge, or nil on a screen that does not form that edge.
    func distance(from point: CGPoint, to edge: InputEdge) -> CGFloat? {
        let screen = outermost(edge)
        guard screen.contains(point) else { return nil }
        return switch edge {
        case .left: point.x - screen.minX
        case .right: screen.maxX - 1 - point.x
        case .top: point.y - screen.minY
        case .bottom: screen.maxY - 1 - point.y
        }
    }

    func position(of point: CGPoint, along edge: InputEdge) -> UInt16 {
        let screen = outermost(edge)
        let fraction =
            switch edge {
            case .left, .right: (point.y - screen.minY) / max(screen.height - 1, 1)
            case .top, .bottom: (point.x - screen.minX) / max(screen.width - 1, 1)
            }
        return UInt16((min(max(fraction, 0), 1) * CGFloat(UInt16.max)).rounded())
    }

    /// Moves a point, stopping at the outside of the screens as a real mouse does.
    func moving(_ point: CGPoint, by delta: CGVector) -> CGPoint {
        let target = CGPoint(x: point.x + delta.dx, y: point.y + delta.dy)
        if screens.contains(where: { $0.contains(target) }) { return target }
        return clamp(target, to: nearestScreen(to: point))
    }

    /// The nearest point on any screen, for when the screens have changed.
    func nearestPoint(to point: CGPoint) -> CGPoint {
        clamp(point, to: nearestScreen(to: point))
    }

    private func nearestScreen(to point: CGPoint) -> CGRect {
        func distance(_ screen: CGRect) -> CGFloat {
            let nearest = clamp(point, to: screen)
            return hypot(nearest.x - point.x, nearest.y - point.y)
        }
        return screens.min { distance($0) < distance($1) }!
    }

    private func clamp(_ point: CGPoint, to screen: CGRect) -> CGPoint {
        CGPoint(
            x: min(max(point.x, screen.minX), screen.maxX - 1),
            y: min(max(point.y, screen.minY), screen.maxY - 1))
    }
}
