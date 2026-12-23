import CoreGraphics
import GhostMediaProtocolBridge

/// Where to draw the monitors of both computers. This Mac stays in the middle, and there is
/// room for the client on every side, so the scale does not change during a drag.
struct DeskPicture {
    struct Shape: Equatable {
        let monitor: DeskMonitor
        let number: Int
        let frame: CGRect
    }
    struct Line: Equatable {
        let from: CGPoint
        let to: CGPoint
    }

    let desk: Desk
    let own, client: [Shape]
    /// The parts of edges through which the mouse crosses, on both computers.
    let crossings: [Line]
    /// Points for each real pixel.
    let scale: CGFloat

    private let origin: CGPoint
    /// In real pixels, as the shared code lays them out.
    private let ownBounds, clientBounds: CGRect

    init?(desk: Desk, size: CGSize) {
        guard let layout = try? desk.layout() else { return nil }
        func rect(_ raw: DeskRect) -> CGRect {
            CGRect(
                x: Double(raw.x), y: Double(raw.y), width: Double(raw.width),
                height: Double(raw.height))
        }
        let (ownRects, clientRects) = (layout.own.map(rect), layout.other.map(rect))
        let ownBounds = ownRects.reduce(CGRect.null) { $0.union($1) }
        let clientBounds = clientRects.reduce(CGRect.null) { $0.union($1) }
        let scale = min(
            size.width / (ownBounds.width + 2 * clientBounds.width),
            size.height / (ownBounds.height + 2 * clientBounds.height))
        let origin = CGPoint(
            x: size.width / 2 - ownBounds.midX * scale,
            y: size.height / 2 - ownBounds.midY * scale)
        func shapes(_ monitors: [DeskMonitor], _ rects: [CGRect]) -> [Shape] {
            zip(monitors, rects).enumerated().map { index, pair in
                Shape(
                    monitor: pair.0, number: index + 1,
                    frame: CGRect(
                        x: origin.x + pair.1.minX * scale, y: origin.y + pair.1.minY * scale,
                        width: pair.1.width * scale, height: pair.1.height * scale))
            }
        }
        let own = shapes(desk.own, ownRects), client = shapes(desk.other, clientRects)
        func lines(_ parts: [DeskEdgePart]?, _ shapes: [Shape]) -> [Line] {
            (parts ?? []).compactMap { part in
                shapes.first { $0.monitor.id == part.monitor }.map { Self.line(part, on: $0.frame) }
            }
        }
        let other = (try? desk.place.flipped()).flatMap {
            try? Desk(own: desk.other, other: desk.own, place: $0)
        }
        crossings = lines(try? desk.exits(), own) + lines(try? other?.exits(), client)
        (self.desk, self.own, self.client, self.scale, self.origin) =
            (desk, own, client, scale, origin)
        (self.ownBounds, self.clientBounds) = (ownBounds, clientBounds)
    }

    private static func line(_ part: DeskEdgePart, on frame: CGRect) -> Line {
        let first = CGFloat(part.range.lowerBound) / CGFloat(UInt16.max)
        let last = CGFloat(part.range.upperBound) / CGFloat(UInt16.max)
        func point(_ along: CGFloat) -> CGPoint {
            switch part.edge {
            case .left: CGPoint(x: frame.minX, y: frame.minY + along * frame.height)
            case .right: CGPoint(x: frame.maxX, y: frame.minY + along * frame.height)
            case .top: CGPoint(x: frame.minX + along * frame.width, y: frame.minY)
            case .bottom: CGPoint(x: frame.minX + along * frame.width, y: frame.maxY)
            }
        }
        return Line(from: point(first), to: point(last))
    }

    /// Where the client is dropped after a drag by so many points, in real pixels.
    func dropPoint(after drag: CGSize) -> (x: Int32, y: Int32) {
        // Far outside the window means no more than far away.
        func limited(_ value: CGFloat) -> Int32 { Int32(min(max(value, -1_000_000), 1_000_000)) }
        return (
            limited(clientBounds.minX + drag.width / scale),
            limited(clientBounds.minY + drag.height / scale)
        )
    }

    /// Beside this Mac, level with its top or left end.
    func dropPoint(toward edge: InputEdge) -> (x: Int32, y: Int32) {
        switch edge {
        case .left: (Int32(ownBounds.minX - clientBounds.width), Int32(ownBounds.minY))
        case .right: (Int32(ownBounds.maxX), Int32(ownBounds.minY))
        case .top: (Int32(ownBounds.minX), Int32(ownBounds.minY - clientBounds.height))
        case .bottom: (Int32(ownBounds.minX), Int32(ownBounds.maxY))
        }
    }

    /// The desk as it would be after dropping the client there.
    func afterDrop(_ point: (x: Int32, y: Int32)) -> Desk? {
        (try? desk.dropped(x: point.x, y: point.y, revision: 1)).flatMap {
            try? Desk(own: desk.own, other: desk.other, place: $0)
        }
    }
}
