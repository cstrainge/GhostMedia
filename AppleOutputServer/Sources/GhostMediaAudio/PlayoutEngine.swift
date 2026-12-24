import Foundation
import GhostMediaAudioRealtime
import GhostMediaProtocolBridge

/// Where the engine sends audio. `AppleAudioOutput` in the app, a simulated device in tests.
public protocol PlayoutSink: AnyObject {
    /// Nil while there is no usable output.
    var route: AudioOutputRoute? { get }
    var bufferedFrames: Int { get }
    /// Times the device ran out of audio since the sink was created.
    var underflowEvents: UInt64 { get }
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult
    func beginPlayout(epoch: UInt64) -> Bool
    /// Nobody writes any more. Goes silent without counting that as running out.
    func endPlayout(epoch: UInt64)
}

extension PlayoutSink {
    public func endPlayout(epoch: UInt64) {}
}

public enum PlayoutError: Error, Equatable, Sendable {
    case resamplerAllocationFailed
    case unsupportedSampleRate(Double)
}

public struct PlayoutMetrics: Equatable, Sendable {
    public let jitter: JitterMetrics
    /// Correction applied to the source rate; positive drains the buffer faster.
    public let driftPPM: Double
    /// Audio waiting in the jitter buffer and the output ring.
    public let bufferedMilliseconds: Double
    public let targetMilliseconds: Double
    /// Sender timestamp the device is now taking, or nil if nothing has played.
    public let renderedMediaTimestamp: UInt64?
    /// Flushes because occupancy stayed over 20 ms from target for 3 s.
    public let unstableReprimes: UInt64
    public let routeChanges: UInt64
}

/// Moves received PCM from the jitter buffer to the output, matching the sender's clock
/// to the output device's. Confine it to one worker thread, and call `service` at least
/// every 5 ms.
///
/// The ring always holds a small reserve, filled with silence while priming, so the
/// playout target stays in the jitter buffer where it can absorb network delay.
public final class PlayoutEngine {
    private static let sourceRate = 48_000.0
    /// How late the worker may run without the device running dry.
    private static let ringMarginMilliseconds = 10.0
    /// Time for packets that arrived during a stall to reach the jitter buffer.
    private static let catchUpDelayNanoseconds: UInt64 = 20_000_000
    private static let maximumReserveMilliseconds = 85.0

    private let sink: any PlayoutSink
    private let jitter: JitterBuffer
    private let resampler: OpaquePointer
    private var drift = DriftController()
    private var isStarted = false
    private var route: AudioOutputRoute?
    private var reserveFrames = 0
    private var output: [Float] = []
    private var block = [Int16](repeating: 0, count: JitterBuffer.blockSamples)
    private let silence = [Int16](repeating: 0, count: JitterBuffer.blockSamples)
    private var unstableReprimes: UInt64 = 0
    private var routeChanges: UInt64 = 0
    private var seenUnderflows: UInt64 = 0
    private var catchUpAt: UInt64?
    /// End of the last block pulled from the jitter buffer.
    private var pulledTimestamp: UInt64?

    public init(sink: any PlayoutSink, playoutTargetMilliseconds: UInt32) throws {
        jitter = try JitterBuffer(playoutTargetMilliseconds: playoutTargetMilliseconds)
        guard let resampler = gm_resampler_create() else {
            throw PlayoutError.resamplerAllocationFailed
        }
        self.resampler = resampler
        self.sink = sink
    }

    deinit {
        gm_resampler_destroy(resampler)
    }

    /// Call for `stream.start`. Discards audio from any earlier stream.
    public func start(nowNanoseconds: UInt64) throws {
        try jitter.start(nowNanoseconds: nowNanoseconds)
        drift = DriftController()
        pulledTimestamp = nil
        isStarted = true
    }

    /// Later `service` calls play silence.
    public func stop() throws {
        try jitter.stop()
        isStarted = false
    }

    /// `payload` must come from an authenticated, non-replayed audio packet.
    @discardableResult
    public func insert(
        mediaTimestamp: UInt64, payload: Data, nowNanoseconds: UInt64
    ) throws -> JitterInsertResult {
        let result = try jitter.insert(
            mediaTimestamp: mediaTimestamp, payload: payload, nowNanoseconds: nowNanoseconds
        )
        if result == .discontinuity { drift.restartWindow() }
        return result
    }

    /// Tops up the output.
    public func service(nowNanoseconds: UInt64) throws {
        guard let current = sink.route else {
            route = nil
            return
        }
        if current != route { try adopt(current, nowNanoseconds: nowNanoseconds) }

        while sink.bufferedFrames < reserveFrames {
            guard try writeBlock(nowNanoseconds: nowNanoseconds, route: current) else {
                route = nil  // It changed underneath us; adopt the new one next time.
                return
            }
        }
        guard sink.beginPlayout(epoch: current.epoch) else {
            route = nil
            return
        }

        let underflows = sink.underflowEvents
        if underflows != seenUnderflows {
            seenUnderflows = underflows
            catchUpAt = nowNanoseconds + Self.catchUpDelayNanoseconds
        }
        if let time = catchUpAt, nowNanoseconds >= time {
            catchUpAt = nil
            try catchUp(nowNanoseconds: nowNanoseconds, route: current)
        }

        let state = try jitter.metrics()
        guard isStarted, state.isPlaying, catchUpAt == nil else { return }
        let error = bufferedMilliseconds(state, route: current)
            - targetMilliseconds(state, route: current)
        if drift.update(
            errorMilliseconds: error, nowSeconds: Double(nowNanoseconds) / 1e9
        ) {
            unstableReprimes += 1
            drift.restartWindow()
            try jitter.start(nowNanoseconds: nowNanoseconds)
        }
    }

    public func metrics() throws -> PlayoutMetrics {
        let state = try jitter.metrics()
        return PlayoutMetrics(
            jitter: state,
            driftPPM: drift.ppm,
            bufferedMilliseconds: route.map { bufferedMilliseconds(state, route: $0) } ?? 0,
            targetMilliseconds: route.map { targetMilliseconds(state, route: $0) } ?? 0,
            renderedMediaTimestamp: route.flatMap { route in
                pulledTimestamp.map {
                    let queued = Double(sink.bufferedFrames) * Self.sourceRate / route.sampleRate
                    return $0 &- UInt64(queued)
                }
            },
            unstableReprimes: unstableReprimes,
            routeChanges: routeChanges
        )
    }

    /// The device's wait during an underflow delays everything after it. Skip that much
    /// now, next to the dropout, instead of playing late while drift correction recovers.
    private func catchUp(nowNanoseconds: UInt64, route: AudioOutputRoute) throws {
        while true {
            let state = try jitter.metrics()
            let excess = bufferedMilliseconds(state, route: route)
                - targetMilliseconds(state, route: route)
            guard state.isPlaying, excess > 5 else { break }
            _ = try pullBlock(nowNanoseconds: nowNanoseconds)
        }
        drift.restartWindow()
    }

    private func adopt(_ newRoute: AudioOutputRoute, nowNanoseconds: UInt64) throws {
        guard gm_resampler_configure(resampler, Self.sourceRate, newRoute.sampleRate) else {
            throw PlayoutError.unsupportedSampleRate(newRoute.sampleRate)
        }
        let capacity = gm_resampler_max_output(resampler, UInt32(JitterBuffer.blockFrames))
        output = [Float](repeating: 0, count: Int(capacity) * 2)

        // One device buffer, plus time for this worker to refill after it is taken.
        let margin = Int(newRoute.sampleRate * Self.ringMarginMilliseconds / 1_000)
        let maximum = Int(newRoute.sampleRate * Self.maximumReserveMilliseconds / 1_000)
        seenUnderflows = sink.underflowEvents
        catchUpAt = nil
        reserveFrames = min(newRoute.deviceBufferFrames + margin, maximum)
        route = newRoute
        routeChanges += 1
        drift = DriftController()  // The new device has a different clock.
        if isStarted { try jitter.start(nowNanoseconds: nowNanoseconds) }
    }

    /// Fills `block` and returns true, or returns false if there is nothing to play yet.
    private func pullBlock(nowNanoseconds: UInt64) throws -> Bool {
        let result = try block.withUnsafeMutableBufferPointer {
            try jitter.pull(into: $0, nowNanoseconds: nowNanoseconds)
        }
        switch result {
        case .audio(let timestamp), .concealed(let timestamp):
            pulledTimestamp = timestamp &+ UInt64(JitterBuffer.blockFrames)
            return true
        case .none:
            return false
        case .repriming, .primeTimeout:
            drift.restartWindow()
            return false
        }
    }

    private func writeBlock(nowNanoseconds: UInt64, route: AudioOutputRoute) throws -> Bool {
        let hasAudio = try pullBlock(nowNanoseconds: nowNanoseconds)
        let frames = gm_resampler_process(
            resampler,
            hasAudio ? block : silence,
            UInt32(JitterBuffer.blockFrames),
            hasAudio ? drift.ppm : 0,
            &output,
            UInt32(output.count / 2)
        )
        precondition(frames >= 0, "resampler output is sized for every block")
        return output.withUnsafeBufferPointer {
            sink.write(UnsafeBufferPointer(rebasing: $0.prefix(Int(frames) * 2)), epoch: route.epoch)
        } == .written
    }

    private func bufferedMilliseconds(_ state: JitterMetrics, route: AudioOutputRoute) -> Double {
        Double(state.bufferedFrames) * 1_000 / Self.sourceRate
            + Double(sink.bufferedFrames) * 1_000 / route.sampleRate
    }

    private func targetMilliseconds(_ state: JitterMetrics, route: AudioOutputRoute) -> Double {
        Double(state.targetFrames) * 1_000 / Self.sourceRate
            + Double(reserveFrames) * 1_000 / route.sampleRate
    }
}
