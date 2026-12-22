import Foundation
import GhostMediaAudioRealtime
import GhostMediaProtocolBridge

/// Where the engine sends audio. `AppleAudioOutput` in the app, a simulated device in tests.
public protocol PlayoutSink: AnyObject {
    /// Nil while there is no usable output.
    var route: AudioOutputRoute? { get }
    var bufferedFrames: Int { get }
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult
    func beginPlayout(epoch: UInt64) -> Bool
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
    private static let ringMarginMilliseconds = 5.0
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

        let state = try jitter.metrics()
        guard isStarted, state.isPlaying else { return }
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
            unstableReprimes: unstableReprimes,
            routeChanges: routeChanges
        )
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
        reserveFrames = min(newRoute.deviceBufferFrames + margin, maximum)
        route = newRoute
        routeChanges += 1
        drift = DriftController()  // The new device has a different clock.
        if isStarted { try jitter.start(nowNanoseconds: nowNanoseconds) }
    }

    private func writeBlock(nowNanoseconds: UInt64, route: AudioOutputRoute) throws -> Bool {
        let result = try block.withUnsafeMutableBufferPointer {
            try jitter.pull(into: $0, nowNanoseconds: nowNanoseconds)
        }
        let hasAudio: Bool
        switch result {
        case .audio, .concealed: hasAudio = true
        case .none: hasAudio = false
        case .repriming, .primeTimeout:
            hasAudio = false
            drift.restartWindow()
        }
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
