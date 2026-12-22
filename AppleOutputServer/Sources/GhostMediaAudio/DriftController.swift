/// Turns buffer occupancy into a resampling correction.
///
/// The clock difference between the machines is constant for minutes at a time, so
/// the integral term learns it and the buffer settles at its target rather than at an
/// offset from it. Time constants are tens of seconds, so the pitch change is inaudible.
struct DriftController {
    static let maximumPPM = 300.0
    static let windowSeconds = 2.0
    static let unstableErrorMilliseconds = 20.0
    static let unstableSeconds = 3.0

    /// ppm per millisecond of error, giving a loop time constant near 50 s.
    private static let proportionalGain = 20.0
    /// ppm per millisecond-second; critically damped with the gain above.
    private static let integralGain = 0.1

    private(set) var ppm = 0.0
    private var integral = 0.0
    private var windowStart: Double?
    private var sum = 0.0
    private var count = 0
    private var outOfRangeSince: Double?

    /// Forgets recent occupancy but keeps the learned clock difference. Use after a flush.
    mutating func restartWindow() {
        windowStart = nil
        outOfRangeSince = nil
        ppm = integral
    }

    /// Returns true if occupancy has stayed too far from target and needs a flush.
    mutating func update(errorMilliseconds: Double, nowSeconds: Double) -> Bool {
        if abs(errorMilliseconds) <= Self.unstableErrorMilliseconds {
            outOfRangeSince = nil
        } else if let since = outOfRangeSince {
            if nowSeconds - since >= Self.unstableSeconds { return true }
        } else {
            outOfRangeSince = nowSeconds
        }

        guard let start = windowStart else {
            windowStart = nowSeconds
            sum = errorMilliseconds
            count = 1
            return false
        }
        sum += errorMilliseconds
        count += 1
        let elapsed = nowSeconds - start
        if elapsed >= Self.windowSeconds {
            let mean = sum / Double(count)
            // Holding the integral while saturated stops it from winding up.
            let candidate = integral + mean * Self.integralGain * elapsed
            let unclamped = mean * Self.proportionalGain + candidate
            ppm = min(max(unclamped, -Self.maximumPPM), Self.maximumPPM)
            if ppm == unclamped || abs(candidate) < abs(integral) { integral = candidate }
            windowStart = nowSeconds
            sum = 0
            count = 0
        }
        return false
    }
}
