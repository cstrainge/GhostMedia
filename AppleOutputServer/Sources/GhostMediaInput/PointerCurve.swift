import CoreGraphics

/// Turns mouse counts into points for the visible pointer only: slow movement stays
/// precise and fast movement goes further. The numbers are starting points for tests.
public struct PointerCurve: Equatable, Sendable {
    public var slowGain: CGFloat = 0.6
    public var fastGain: CGFloat = 1.8
    /// Counts per second at which the gain starts and stops rising.
    public var slowSpeed: CGFloat = 300
    public var fastSpeed: CGFloat = 4000

    public init() {}

    /// The interval is limited so that a pause, or messages that arrive together, cannot
    /// make a movement look much slower or faster than it was.
    func points(counts: CGVector, interval: Double) -> CGVector {
        let speed = hypot(counts.dx, counts.dy) / min(max(interval, 0.004), 0.05)
        let progress = min(max((speed - slowSpeed) / (fastSpeed - slowSpeed), 0), 1)
        let gain = slowGain + (fastGain - slowGain) * progress
        return CGVector(dx: counts.dx * gain, dy: counts.dy * gain)
    }
}
