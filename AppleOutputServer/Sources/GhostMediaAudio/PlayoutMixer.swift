import Foundation

/// Adds up the sound of several playout engines for one output. Each engine writes to a
/// channel of its own as if it had the output to itself, so each follows its own sender's
/// clock. After all engines have been serviced, `service` passes the sum on.
///
/// Confine it, its channels and their engines to one worker thread.
public final class PlayoutMixer {
    private static let chunkFrames = 240
    /// Turning down after a peak is quick, and turning up again is slow enough not to be heard.
    private static let attackFrames = 64
    private static let releaseSeconds = 0.5

    private let output: any PlayoutSink
    private var channels: [Channel] = []
    private var gain: Float = 1
    private var mix = [Float](repeating: 0, count: chunkFrames * 2)

    public init(output: any PlayoutSink) { self.output = output }

    public var route: AudioOutputRoute? { output.route }
    public var underflowEvents: UInt64 { output.underflowEvents }

    /// A new place for one engine to write to. It must be removed when the engine ends:
    /// a channel without an engine holds up the others.
    public func addChannel() -> any PlayoutSink {
        let channel = Channel(output: output)
        channels.append(channel)
        return channel
    }

    /// Drops what the channel has not passed on yet.
    public func removeChannel(_ channel: any PlayoutSink) {
        guard channels.contains(where: { $0 === channel }) else { return }
        channels.removeAll { $0 === channel }
        if channels.isEmpty, let route { output.endPlayout(epoch: route.epoch) }
    }

    /// Passes on as much as every channel has.
    public func service() {
        guard !channels.isEmpty, let route = output.route else { return }
        // After a route change some engines may still have written for the old one.
        for channel in channels where channel.epoch != route.epoch { channel.discard() }
        var frames = channels.map(\.waitingFrames).min() ?? 0
        while frames > 0 {
            let count = min(frames, Self.chunkFrames)
            let result = mix.withUnsafeMutableBufferPointer { buffer in
                let chunk = UnsafeMutableBufferPointer(rebasing: buffer.prefix(count * 2))
                chunk.update(repeating: 0)
                for channel in channels { channel.add(to: chunk) }
                limit(chunk, sampleRate: route.sampleRate)
                return output.write(UnsafeBufferPointer(chunk), epoch: route.epoch)
            }
            guard result == .written else {
                channels.forEach { $0.discard() }
                return
            }
            frames -= count
        }
        if channels.allSatisfy(\.isReady) { _ = output.beginPlayout(epoch: route.epoch) }
    }

    /// Several loud sounds can add up to more than the output can play. One alone passes
    /// unchanged.
    private func limit(_ samples: UnsafeMutableBufferPointer<Float>, sampleRate: Double) {
        guard channels.count > 1 || gain < 1 else { return }
        let peak = samples.reduce(Float(0)) { max($0, abs($1)) }
        let target = peak > 1 ? 1 / peak : 1
        guard target < 1 || gain < 1 else { return }
        let frames = samples.count / 2
        let isAttack = target < gain
        let end = isAttack
            ? target : min(target, gain + Float(Double(frames) / (sampleRate * Self.releaseSeconds)))
        let rampFrames = isAttack ? min(Self.attackFrames, frames) : frames
        let step = (end - gain) / Float(rampFrames)
        for frame in 0..<frames {
            let current = frame < rampFrames ? gain + step * Float(frame + 1) : end
            for sample in [frame * 2, frame * 2 + 1] {
                samples[sample] = min(1, max(-1, samples[sample] * current))
            }
        }
        gain = end
    }

    /// What one engine has written and the mixer has not passed on.
    private final class Channel: PlayoutSink {
        private let output: any PlayoutSink
        private var samples: [Float] = []
        private var start = 0  // Samples before this one are used up.
        private(set) var epoch: UInt64?
        private(set) var isReady = false

        init(output: any PlayoutSink) { self.output = output }

        var waitingFrames: Int { (samples.count - start) / 2 }
        var route: AudioOutputRoute? { output.route }
        var underflowEvents: UInt64 { output.underflowEvents }
        var bufferedFrames: Int {
            (epoch == output.route?.epoch ? waitingFrames : 0) + output.bufferedFrames
        }

        func write(_ new: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
            guard new.count.isMultiple(of: 2) else { return .invalidBlock }
            guard follow(epoch) else { return .staleRoute }
            samples.append(contentsOf: new)
            return .written
        }

        /// The mixer starts the output once every channel is here.
        func beginPlayout(epoch: UInt64) -> Bool {
            isReady = follow(epoch)
            return isReady
        }

        /// Forgets what was written for an earlier route. False if this one is over too.
        private func follow(_ epoch: UInt64) -> Bool {
            guard output.route?.epoch == epoch else { return false }
            if self.epoch != epoch {
                discard()
                self.epoch = epoch
            }
            return true
        }

        func add(to mix: UnsafeMutableBufferPointer<Float>) {
            for index in mix.indices { mix[index] += samples[start + index] }
            start += mix.count
            // Keeps the memory, so that this settles without allocating.
            if start == samples.count { samples.removeAll(keepingCapacity: true); start = 0 }
            if start >= 8_192 { samples.removeFirst(start); start = 0 }
        }

        func discard() {
            samples.removeAll(keepingCapacity: true)
            (start, isReady) = (0, false)
        }
    }
}
