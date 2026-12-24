import Foundation
import Testing

@testable import GhostMediaAudio

private func write(_ value: Float, frames: Int = 240, to sink: any PlayoutSink, epoch: UInt64 = 1) -> AudioWriteResult {
    [Float](repeating: value, count: frames * 2).withUnsafeBufferPointer {
        sink.write($0, epoch: epoch)
    }
}

@Test func oneSoundPassesUnchanged() {
    let device = SimulatedDevice()
    let mixer = PlayoutMixer(output: device)
    let channel = mixer.addChannel()
    #expect(write(1.25, frames: 100, to: channel) == .written)  // The limiter is not for this.
    #expect(channel.bufferedFrames == 100 && device.bufferedFrames == 0)
    mixer.service()
    #expect(channel.bufferedFrames == 100 && device.bufferedFrames == 100)
    #expect(device.latest == [Float](repeating: 1.25, count: 200))
}

@Test func soundsAreAddedAndOnlyAsFarAsAllOfThemReach() {
    let device = SimulatedDevice()
    let mixer = PlayoutMixer(output: device)
    let one = mixer.addChannel(), two = mixer.addChannel()
    _ = write(0.25, frames: 300, to: one)
    _ = write(0.5, frames: 100, to: two)
    mixer.service()
    #expect(device.bufferedFrames == 100 && device.latest.allSatisfy { $0 == 0.75 })
    #expect(one.bufferedFrames == 300 && two.bufferedFrames == 100)
    _ = write(-0.25, frames: 200, to: two)
    mixer.service()
    #expect(device.bufferedFrames == 300 && device.latest.allSatisfy { $0 == 0 })
}

@Test func theOutputEndsOnlyWithTheLastSound() {
    let device = SimulatedDevice()
    let mixer = PlayoutMixer(output: device)
    let one = mixer.addChannel(), two = mixer.addChannel()
    _ = write(0.5, to: one)
    mixer.service()
    #expect(device.bufferedFrames == 0)
    mixer.removeChannel(two)  // It no longer holds up the other.
    mixer.service()
    #expect(device.bufferedFrames == 240 && !device.isEnded)
    mixer.removeChannel(one)
    #expect(device.isEnded)
}

@Test func soundForAnOldRouteIsNeverPlayed() {
    let device = SimulatedDevice()
    let mixer = PlayoutMixer(output: device)
    let one = mixer.addChannel(), two = mixer.addChannel()
    _ = write(0.5, to: one)
    device.changeRoute(sampleRate: 44_100)
    #expect(write(0.5, to: two) == .staleRoute)
    #expect(write(0.25, to: two, epoch: 2) == .written)
    mixer.service()
    #expect(device.bufferedFrames == 0)
    _ = write(0.25, to: one, epoch: 2)
    mixer.service()
    #expect(device.bufferedFrames == 240 && device.latest.allSatisfy { $0 == 0.5 })
}

@Test func loudSoundsTogetherAreTurnedDownSmoothly() {
    let device = SimulatedDevice()
    let mixer = PlayoutMixer(output: device)
    let one = mixer.addChannel(), two = mixer.addChannel()
    var heard: [Float] = []
    func play(_ value: Float, chunks: Int) {
        for _ in 0..<chunks {
            _ = write(value, to: one)
            _ = write(value, to: two)
            mixer.service()
            heard += stride(from: 0, to: device.latest.count, by: 2).map { device.latest[$0] }
        }
    }
    play(1, chunks: 4)
    #expect(heard.allSatisfy { $0 <= 1 })
    #expect(abs(heard.last! - 1) < 0.001)
    heard = []
    play(0.25, chunks: 200)  // One second.
    #expect(abs(heard.first! - 0.25) < 0.01 && heard.last == 0.5)
    #expect(zip(heard, heard.dropFirst()).allSatisfy { abs($0 - $1) < 0.001 })
}

/// Two senders and the output all have clocks of their own, and one sender comes and goes.
@Test func eachSoundFollowsItsOwnClock() throws {
    let device = SimulatedDevice(clockPPM: -20)
    let mixer = PlayoutMixer(output: device)
    func sender(_ ppm: Double, now: Double = 0) throws -> (Simulation, any PlayoutSink) {
        let channel = mixer.addChannel()
        var simulation = try Simulation(device: device, sink: channel, now: now)
        (simulation.senderPPM, simulation.networkJitter) = (ppm - 20, 0.008)
        simulation.drivesDevice = false
        return (simulation, channel)
    }
    var now = 0.0
    func run(_ seconds: Double, _ body: () throws -> Void) throws {
        for _ in 0..<Int(seconds / 0.002) {
            now += 0.002
            device.advance(to: now)
            try body()
            mixer.service()
        }
    }
    func check(_ simulation: Simulation, ppm: Double) throws {
        let metrics = try simulation.engine.metrics()
        #expect(abs(metrics.driftPPM - ppm) < 25)
        #expect(abs(metrics.bufferedMilliseconds - metrics.targetMilliseconds) < 12)
        #expect(metrics.jitter.concealedPackets == 0 && metrics.jitter.reprimes == 0)
        #expect(metrics.unstableReprimes == 0)
    }

    var (one, _) = try sender(150)
    try run(2) { try one.run(seconds: 0.002) }
    var (two, second) = try sender(-150, now: now)
    try run(400) {
        try one.run(seconds: 0.002)
        try two.run(seconds: 0.002)
    }
    try check(one, ppm: 150)
    try check(two, ppm: -150)
    mixer.removeChannel(second)
    try run(20) { try one.run(seconds: 0.002) }
    try check(one, ppm: 150)
    #expect(device.underflows == 0)
}
