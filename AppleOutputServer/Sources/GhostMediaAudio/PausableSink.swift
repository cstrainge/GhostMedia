import Foundation

/// Passes audio through, or replaces it with silence while paused. The wrapped output
/// keeps timing either way, so a stream stays in step and resumes at once.
public final class PausableSink: PlayoutSink, @unchecked Sendable {
    private let output: any PlayoutSink
    private let lock = NSLock()
    private var paused: Bool  // Guarded by lock.
    private var silence: [Float] = []  // Used only by the writing thread.

    public init(_ output: any PlayoutSink, isPaused: Bool = false) {
        self.output = output
        paused = isPaused
    }

    public var isPaused: Bool {
        get { lock.withLock { paused } }
        set { lock.withLock { paused = newValue } }
    }

    public var route: AudioOutputRoute? { output.route }
    public var bufferedFrames: Int { output.bufferedFrames }
    public var underflowEvents: UInt64 { output.underflowEvents }
    public func beginPlayout(epoch: UInt64) -> Bool { output.beginPlayout(epoch: epoch) }
    public func endPlayout(epoch: UInt64) { output.endPlayout(epoch: epoch) }

    public func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        guard isPaused else { return output.write(samples, epoch: epoch) }
        if silence.count < samples.count { silence = [Float](repeating: 0, count: samples.count) }
        return silence.withUnsafeBufferPointer {
            output.write(UnsafeBufferPointer(rebasing: $0.prefix(samples.count)), epoch: epoch)
        }
    }
}
