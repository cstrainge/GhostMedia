import CoreGraphics
import GhostMediaProtocolBridge

/// A part of a monitor's edge that leads to another computer.
public struct ScreenExit: Equatable, Sendable {
    public let monitor: UInt32
    public let edge: InputEdge
    /// From the top or left end, with both ends included.
    public let range: ClosedRange<UInt16>

    public init(monitor: UInt32, edge: InputEdge, range: ClosedRange<UInt16> = 0...UInt16.max) {
        (self.monitor, self.edge, self.range) = (monitor, edge, range)
    }

    /// How far a movement goes out through this edge.
    func outward(_ movement: CGVector) -> Double {
        switch edge {
        case .left: -movement.dx
        case .right: movement.dx
        case .top: -movement.dy
        case .bottom: movement.dy
        }
    }
}

/// This computer's screens, in global points with y downward.
public struct ScreenLayout: Equatable, Sendable {
    public let screens: [CGRect]
    /// The monitor ID of each screen.
    let ids: [UInt32]

    /// List the main screen first. Returns nil without a usable screen.
    public init?(monitors: [(id: UInt32, frame: CGRect)]) {
        let usable = monitors.filter { $0.frame.width >= 1 && $0.frame.height >= 1 }
        guard !usable.isEmpty else { return nil }
        (screens, ids) = (usable.map(\.frame), usable.map(\.id))
    }

    /// Numbers the monitors from 1.
    public init?(screens: [CGRect]) {
        self.init(monitors: screens.enumerated().map { (UInt32($0.offset + 1), $0.element) })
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

    /// The whole of the edge that reaches furthest, as an exit.
    public func wholeEdge(_ edge: InputEdge) -> ScreenExit {
        let screen = outermost(edge)
        return ScreenExit(monitor: ids[screens.firstIndex(of: screen)!], edge: edge)
    }

    /// Where the pointer arrives: well inside the edge, so that a small movement back
    /// cannot send it home. A monitor that is gone is replaced by the main one.
    func arrival(
        on monitor: UInt32, through edge: InputEdge, position: UInt16, inset: CGFloat
    ) -> CGPoint {
        let screen = screen(monitor) ?? screens[0]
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

    /// How far a point is from the edge of an exit, or nil on another monitor.
    func distance(from point: CGPoint, to exit: ScreenExit) -> CGFloat? {
        guard let screen = screen(exit.monitor), screen.contains(point) else { return nil }
        return switch exit.edge {
        case .left: point.x - screen.minX
        case .right: screen.maxX - 1 - point.x
        case .top: point.y - screen.minY
        case .bottom: screen.maxY - 1 - point.y
        }
    }

    /// Whether a point is at the very edge, within the part that is an exit.
    func isAt(_ exit: ScreenExit, _ point: CGPoint) -> Bool {
        guard let distance = distance(from: point, to: exit), distance < 1 else { return false }
        return exit.range.contains(position(of: point, along: exit))
    }

    /// The position along the whole edge, not only along the exit.
    func position(of point: CGPoint, along exit: ScreenExit) -> UInt16 {
        let screen = screen(exit.monitor) ?? screens[0]
        let fraction =
            switch exit.edge {
            case .left, .right: (point.y - screen.minY) / max(screen.height - 1, 1)
            case .top, .bottom: (point.x - screen.minX) / max(screen.width - 1, 1)
            }
        return UInt16((min(max(fraction, 0), 1) * CGFloat(UInt16.max)).rounded())
    }

    private func screen(_ monitor: UInt32) -> CGRect? {
        ids.firstIndex(of: monitor).map { screens[$0] }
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

    func nearestScreen(to point: CGPoint) -> CGRect {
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
