import Foundation
import GhostMediaAudioRealtime
import Testing

@testable import GhostMediaAudio

// MARK: - Resampler

/// Resamples a sine and returns its worst deviation from an ideal one, in dB.
private func residual(destination: Double, ppm: Double, frequency: Double) throws -> Double {
    let resampler = try #require(gm_resampler_create())
    defer { gm_resampler_destroy(resampler) }
    #expect(gm_resampler_configure(resampler, 48_000, destination))
    let capacity = gm_resampler_max_output(resampler, 240)
    var output = [Float](repeating: 0, count: Int(capacity) * 2)
    var results: [Float] = []
    for blockIndex in 0..<100 {
        let input = (0..<240).flatMap { frame -> [Int16] in
            let angle = 2 * Double.pi * frequency * Double(blockIndex * 240 + frame) / 48_000
            let value = Int16((sin(angle) * 16_384).rounded())
            return [value, -value]
        }
        let count = gm_resampler_process(resampler, input, 240, ppm, &output, capacity)
        #expect(count > 0)
        results += output.prefix(Int(count) * 2)
    }
    let step = 48_000 / destination * (1 + ppm * 1e-6)
    var worst = 0.0
    for frame in 200..<(results.count / 2) {
        let ideal = sin(2 * .pi * frequency * Double(frame) * step / 48_000) * 0.5
        worst = max(worst, abs(Double(results[frame * 2]) - ideal))
        #expect(results[frame * 2] == -results[frame * 2 + 1])
    }
    return 20 * log10(worst / 0.5)
}

@Test(arguments: [44_100.0, 48_000, 96_000, 192_000], [-300.0, 0, 300])
func resamplerIsTransparent(destination: Double, ppm: Double) throws {
    #expect(try residual(destination: destination, ppm: ppm, frequency: 997) < -75)
    #expect(try residual(destination: destination, ppm: ppm, frequency: 15_000) < -70)
}

@Test
func resamplerAppliesItsRateExactly() throws {
    let resampler = try #require(gm_resampler_create())
    defer { gm_resampler_destroy(resampler) }
    let input = [Int16](repeating: 0, count: 480)
    let capacity = gm_resampler_max_output(resampler, 240)
    var output = [Float](repeating: 0, count: Int(capacity) * 2)
    var total = 0
    for _ in 0..<10_000 {
        total += Int(gm_resampler_process(resampler, input, 240, 100, &output, capacity))
    }
    // 2.4 M frames at +100 ppm yields 240 fewer, less the filter's delay.
    #expect(abs(total - (2_400_000 - 240 - 32)) <= 2)
    #expect(gm_resampler_process(resampler, input, 240, 100, &output, capacity - 1) == -1)
    #expect(!gm_resampler_configure(resampler, 48_000, 1_000))
}

// MARK: - Engine

/// A device that takes fixed-size buffers at its own clock rate.
final class SimulatedDevice: PlayoutSink {
    private(set) var route: AudioOutputRoute?
    private(set) var bufferedFrames = 0
    private(set) var underflows = 0
    var underflowEvents: UInt64 { UInt64(underflows) }
    private(set) var peak: Float = 0
    private(set) var latest: [Float] = []
    private(set) var isEnded = false
    private let clockPPM: Double
    private var isPlaying = false
    private var taken = 0.0
    private var epoch: UInt64 = 0
    private var lastSeconds = 0.0

    init(sampleRate: Double = 48_000, clockPPM: Double = 0, bufferFrames: Int = 512) {
        self.clockPPM = clockPPM
        changeRoute(sampleRate: sampleRate, bufferFrames: bufferFrames)
    }

    func changeRoute(sampleRate: Double, bufferFrames: Int = 512) {
        epoch += 1
        route = AudioOutputRoute(
            epoch: epoch, sampleRate: sampleRate,
            deviceBufferFrames: bufferFrames, deviceLatencyFrames: nil
        )
        bufferedFrames = 0
        isPlaying = false
        taken = 0
    }

    func disconnect() { route = nil }
    func resetPeak() { peak = 0 }

    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        guard epoch == route?.epoch else { return .staleRoute }
        bufferedFrames += samples.count / 2
        for sample in samples { peak = max(peak, abs(sample)) }
        latest = Array(samples)
        return .written
    }

    func beginPlayout(epoch: UInt64) -> Bool {
        guard epoch == route?.epoch else { return false }
        isPlaying = true
        return true
    }

    func endPlayout(epoch: UInt64) {
        (isPlaying, isEnded, bufferedFrames) = (false, true, 0)
    }

    func advance(to seconds: Double) {
        defer { lastSeconds = seconds }
        guard let route, isPlaying else { return }
        taken += (seconds - lastSeconds) * route.sampleRate * (1 + clockPPM * 1e-6)
        while taken >= Double(route.deviceBufferFrames) {
            taken -= Double(route.deviceBufferFrames)
            if bufferedFrames < route.deviceBufferFrames { underflows += 1 }
            bufferedFrames = max(0, bufferedFrames - route.deviceBufferFrames)
        }
    }
}

/// Runs a 48 kHz sender, a network, and the engine against simulated time.
struct Simulation {
    let device: SimulatedDevice
    let engine: PlayoutEngine
    var senderPPM = 0.0
    /// Largest random delay added to each packet.
    var networkJitter = 0.0
    var isSending = true
    /// False if several share the device, and something else advances it.
    var drivesDevice = true
    private var generator = SeededGenerator(state: 42)
    private var now = 0.0
    private var nextSend = 0.0
    private var timestamp: UInt64 = 0
    private var inFlight: [(arrival: Double, timestamp: UInt64)] = []
    private let payload = Data(repeating: 0x20, count: 960)

    init(
        device: SimulatedDevice, sink: (any PlayoutSink)? = nil, targetMilliseconds: UInt32 = 30,
        now: Double = 0
    ) throws {
        self.device = device
        (self.now, nextSend) = (now, now)
        engine = try PlayoutEngine(
            sink: sink ?? device, playoutTargetMilliseconds: targetMilliseconds)
        try engine.start(nowNanoseconds: UInt64(now * 1e9))
    }

    /// The worker does not run, while the sender and the device carry on.
    mutating func stall(seconds: Double) { now += seconds }

    mutating func run(seconds: Double) throws {
        let end = now + seconds
        while now < end {
            now += 0.002
            while nextSend <= now {
                if isSending {
                    let delay = networkJitter > 0
                        ? Double.random(in: 0...networkJitter, using: &generator) : 0
                    inFlight.append((nextSend + delay, timestamp))
                }
                timestamp += 240
                nextSend += 0.005 / (1 + senderPPM * 1e-6)
            }
            let nanoseconds = UInt64(now * 1e9)
            for packet in inFlight where packet.arrival <= now {
                try engine.insert(
                    mediaTimestamp: packet.timestamp, payload: payload, nowNanoseconds: nanoseconds
                )
            }
            inFlight.removeAll { $0.arrival <= now }
            if drivesDevice { device.advance(to: now) }
            try engine.service(nowNanoseconds: nanoseconds)
        }
    }
}

struct SeededGenerator: RandomNumberGenerator {
    var state: UInt64
    mutating func next() -> UInt64 {
        state &+= 0x9e37_79b9_7f4a_7c15
        var z = state
        z = (z ^ (z >> 30)) &* 0xbf58_476d_1ce4_e5b9
        z = (z ^ (z >> 27)) &* 0x94d0_49bb_1331_11eb
        return z ^ (z >> 31)
    }
}

@Test(arguments: [-150.0, 0, 150])
func engineLearnsClockDriftWithoutDropouts(driftPPM: Double) throws {
    var simulation = try Simulation(device: SimulatedDevice(clockPPM: -20))
    simulation.senderPPM = driftPPM - 20
    simulation.networkJitter = 0.008
    try simulation.run(seconds: 600)
    let metrics = try simulation.engine.metrics()
    #expect(abs(metrics.driftPPM - driftPPM) < 25)
    #expect(abs(metrics.bufferedMilliseconds - metrics.targetMilliseconds) < 12)
    #expect(metrics.jitter.concealedPackets == 0)
    #expect(metrics.jitter.reprimes == 0)
    #expect(metrics.unstableReprimes == 0)
    #expect(simulation.device.underflows == 0)
}

@Test(arguments: [UInt32(15), 30, 120])
func engineHoldsEachPlayoutTarget(target: UInt32) throws {
    var simulation = try Simulation(device: SimulatedDevice(), targetMilliseconds: target)
    try simulation.run(seconds: 30)
    let metrics = try simulation.engine.metrics()
    #expect(metrics.jitter.concealedPackets == 0)
    #expect(simulation.device.underflows == 0)
    #expect(abs(metrics.bufferedMilliseconds - metrics.targetMilliseconds) < 12)
}

@Test
func engineReprimesAfterRouteAndRateChange() throws {
    let device = SimulatedDevice()
    var simulation = try Simulation(device: device)
    try simulation.run(seconds: 2)
    device.disconnect()
    try simulation.run(seconds: 1)
    device.changeRoute(sampleRate: 44_100, bufferFrames: 441)
    device.resetPeak()
    try simulation.run(seconds: 2)
    let metrics = try simulation.engine.metrics()
    #expect(metrics.routeChanges == 2)
    #expect(metrics.jitter.isPlaying)
    #expect(device.peak > 0.2)
    #expect(device.underflows == 0)
}

@Test
func engineRecoversFromAnOutageWithoutUnderflowingTheDevice() throws {
    var simulation = try Simulation(device: SimulatedDevice())
    try simulation.run(seconds: 2)
    simulation.isSending = false
    try simulation.run(seconds: 1)
    #expect(try !simulation.engine.metrics().jitter.isPlaying)
    simulation.isSending = true
    try simulation.run(seconds: 1)
    let metrics = try simulation.engine.metrics()
    #expect(metrics.jitter.isPlaying)
    #expect(metrics.jitter.reprimes == 1)
    #expect(simulation.device.underflows == 0)
}

@Test
func engineRidesOutShortStallsAndCatchesUpAfterLongOnes() throws {
    var simulation = try Simulation(device: SimulatedDevice())
    try simulation.run(seconds: 10)
    simulation.stall(seconds: 0.008)
    try simulation.run(seconds: 1)
    #expect(simulation.device.underflows == 0)

    let before = try simulation.engine.metrics()
    simulation.stall(seconds: 0.06)
    try simulation.run(seconds: 0.1)
    let after = try simulation.engine.metrics()
    #expect(simulation.device.underflows > 0)
    #expect(abs(after.bufferedMilliseconds - after.targetMilliseconds) < 12)
    try simulation.run(seconds: 10)
    let settled = try simulation.engine.metrics()
    #expect(abs(settled.driftPPM - before.driftPPM) < 60)
    #expect(settled.unstableReprimes == 0 && settled.jitter.reprimes == 0)
}

@Test
func stoppedEngineIsSilent() throws {
    var simulation = try Simulation(device: SimulatedDevice())
    try simulation.run(seconds: 1)
    simulation.isSending = false
    try simulation.engine.stop()
    try simulation.run(seconds: 0.05)
    simulation.device.resetPeak()
    try simulation.run(seconds: 0.5)
    #expect(simulation.device.peak == 0)
    #expect(simulation.device.underflows == 0)
}

@Test
func controllerFlagsOnlySustainedInstability() {
    var controller = DriftController()
    let samples = [(25.0, 0.0), (25, 2.9), (5, 2.95), (-25, 3), (-25, 6)]
    let flags = samples.map { controller.update(errorMilliseconds: $0.0, nowSeconds: $0.1) }
    #expect(flags == [false, false, false, false, true])
    for second in 10..<200 {
        _ = controller.update(errorMilliseconds: 19, nowSeconds: Double(second))
        #expect(abs(controller.ppm) <= DriftController.maximumPPM)
    }
}

@Test
func pausingSilencesWithoutInterruptingTiming() throws {
    let device = SimulatedDevice()
    let sink = PausableSink(device, isPaused: true)
    let samples = [Float](repeating: 0.5, count: 480)
    #expect(samples.withUnsafeBufferPointer { sink.write($0, epoch: 1) } == .written)
    #expect(device.peak == 0 && device.bufferedFrames == 240)
    sink.isPaused = false
    #expect(samples.withUnsafeBufferPointer { sink.write($0, epoch: 1) } == .written)
    #expect(device.peak == 0.5 && device.bufferedFrames == 480)
}
