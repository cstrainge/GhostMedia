import AudioToolbox
import Foundation
import GhostMediaAudioRealtime
import Testing

@testable import GhostMediaAudio

private func makeRing(limit: UInt32, maximum: UInt32? = nil) throws -> PCMRing {
    let ring = try #require(PCMRing(maximumLimitFrames: maximum ?? limit))
    #expect(ring.setLimit(limit))
    return ring
}

/// Left carries the frame number and right its negative, so tearing is detectable.
private func frames(_ range: Range<Int>) -> [Float] {
    range.flatMap { [Float($0), -Float($0)] }
}

private func write(_ samples: [Float], to ring: PCMRing) -> Bool {
    samples.withUnsafeBufferPointer { ring.write($0) }
}

private func read(_ count: Int, from ring: PCMRing) -> (rendered: Int, samples: [Float]) {
    var samples = [Float](repeating: .nan, count: count * 2)
    let rendered = gm_audio_ring_read(ring.handle, &samples, UInt32(count))
    return (Int(rendered), samples)
}

@Test
func ringPreservesOrderAndChannelsAcrossWraparound() throws {
    let ring = try makeRing(limit: 8)
    ring.setActive(true)
    for start in stride(from: 1, to: 500, by: 5) {
        #expect(write(frames(start..<start + 5), to: ring))
        #expect(ring.bufferedFrames == 5)
        let result = read(5, from: ring)
        #expect(result.rendered == 5)
        #expect(result.samples == frames(start..<start + 5))
    }
    #expect(ring.statistics.underflowEvents == 0)
    #expect(ring.statistics.overflowFrames == 0)
}

@Test
func underflowPadsWithSilenceAndIsCounted() throws {
    let ring = try makeRing(limit: 8)
    #expect(write(frames(1..<4), to: ring))
    ring.setActive(true)
    let result = read(5, from: ring)
    #expect(result.rendered == 3)
    #expect(result.samples == frames(1..<4) + [0, 0, 0, 0])
    #expect(ring.statistics.underflowEvents == 1)
    #expect(ring.statistics.underflowFrames == 2)
}

@Test
func inactiveRingIsSilentAndConsumesNothing() throws {
    let ring = try makeRing(limit: 8)
    #expect(write(frames(1..<4), to: ring))
    let silent = read(3, from: ring)
    #expect(silent.rendered == 0)
    #expect(silent.samples == [Float](repeating: 0, count: 6))
    #expect(ring.statistics.underflowEvents == 0)
    ring.setActive(true)
    #expect(read(3, from: ring).samples == frames(1..<4))
}

@Test
func overflowDropsTheOldestFrames() throws {
    // Enough to lap the backing storage, not just the limit.
    let ring = try makeRing(limit: 4)
    for start in stride(from: 1, to: 41, by: 4) {
        #expect(write(frames(start..<start + 4), to: ring))
    }
    #expect(ring.bufferedFrames == 4)
    ring.setActive(true)
    #expect(read(4, from: ring).samples == frames(37..<41))
    #expect(ring.statistics.overflowFrames == 36)
}

@Test
func flushDiscardsBufferedAudioAndRequiresReactivation() throws {
    let ring = try makeRing(limit: 8)
    #expect(write(frames(1..<6), to: ring))
    ring.setActive(true)
    ring.flush()
    #expect(ring.bufferedFrames == 0)
    #expect(write(frames(10..<12), to: ring))
    #expect(read(2, from: ring).rendered == 0)
    ring.setActive(true)
    #expect(read(2, from: ring).samples == frames(10..<12))
    #expect(ring.statistics.overflowFrames == 0)
}

@Test
func invalidSizesAreRejected() throws {
    #expect(PCMRing(maximumLimitFrames: 0) == nil)
    let ring = try makeRing(limit: 4, maximum: 8)
    #expect(!ring.setLimit(0))
    #expect(!ring.setLimit(9))
    #expect(!write(frames(0..<5), to: ring))
    #expect(!write([1, 2, 3], to: ring))
    #expect(ring.bufferedFrames == 0)
}

@Test
func renderCallbackFillsTheBufferAndRejectsABadLayout() throws {
    let ring = try makeRing(limit: 8)
    #expect(write(frames(1..<5), to: ring))
    ring.setActive(true)
    var samples = [Float](repeating: .nan, count: 8)
    samples.withUnsafeMutableBytes { bytes in
        var list = AudioBufferList(
            mNumberBuffers: 1,
            mBuffers: AudioBuffer(
                mNumberChannels: 2,
                mDataByteSize: UInt32(bytes.count),
                mData: bytes.baseAddress
            )
        )
        var flags = AudioUnitRenderActionFlags()
        var time = AudioTimeStamp()
        let context = UnsafeMutableRawPointer(ring.handle)
        #expect(gm_audio_ring_render(context, &flags, &time, 0, 5, &list) == kAudio_ParamError)
        #expect(gm_audio_ring_render(context, &flags, &time, 0, 4, &list) == noErr)
        #expect(!flags.contains(.unitRenderAction_OutputIsSilence))
    }
    #expect(samples == frames(1..<5))
}

/// The producer runs unpaced, so it constantly laps the reader. Whatever the reader
/// gets must be whole frames in increasing order, or silence.
@Test
func concurrentOverrunNeverTearsOrReordersFrames() throws {
    let ring = try makeRing(limit: 64)
    ring.setActive(true)
    let last = 2_000_000  // Float represents every integer up to 2^24.
    let producer = Thread {
        var next = 1
        while next < last {
            _ = write(frames(next..<next + 16), to: ring)
            next += 16
        }
    }
    producer.start()

    var previous: Float = 0
    var received = 0
    var faults = 0
    let deadline = ContinuousClock.now + .seconds(30)
    while previous < Float(last - 16), ContinuousClock.now < deadline {
        let samples = read(48, from: ring).samples
        for index in stride(from: 0, to: samples.count, by: 2) where samples[index] != 0 {
            if samples[index] != -samples[index + 1] || samples[index] <= previous { faults += 1 }
            previous = samples[index]
            received += 1
        }
    }
    #expect(faults == 0)
    #expect(received > 0)
    #expect(previous >= Float(last - 16))
}

#if os(macOS)
@Test
func stoppedOutputRejectsAudio() throws {
    let output = try AppleAudioOutput()
    #expect(output.state == .stopped)
    let result = [Float](repeating: 0, count: 480).withUnsafeBufferPointer {
        output.write($0, epoch: 0)
    }
    #expect(result == .staleRoute)
    #expect(!output.beginPlayout(epoch: 0))
    #expect(!output.flush(epoch: 0))
}

@Test
func ringHoldsOneHundredMillisecondsAtTheDeviceRate() {
    #expect(AppleAudioOutput.ringFrames(sampleRate: 48_000) == 4_800)
    #expect(AppleAudioOutput.ringFrames(sampleRate: 44_100) == 4_410)
}
#endif

/// Renders constant full-scale audio at a chosen sample time and returns the left channel.
private func renderOnes(_ ring: PCMRing, frames: Int = 480, at sampleTime: Double) -> [Float] {
    let input = [Float](repeating: 1, count: frames * 2)
    #expect(input.withUnsafeBufferPointer { ring.write($0) })
    var output = [Float](repeating: -1, count: frames * 2)
    output.withUnsafeMutableBytes { bytes in
        var flags = AudioUnitRenderActionFlags()
        var time = AudioTimeStamp()
        time.mSampleTime = sampleTime
        time.mFlags = .sampleTimeValid
        var list = AudioBufferList(mNumberBuffers: 1, mBuffers: AudioBuffer(
            mNumberChannels: 2, mDataByteSize: UInt32(bytes.count), mData: bytes.baseAddress
        ))
        #expect(gm_audio_ring_render(
            UnsafeMutableRawPointer(ring.handle), &flags, &time, 0, UInt32(frames), &list
        ) == noErr)
    }
    return stride(from: 0, to: output.count, by: 2).map { output[$0] }
}

private func largestStep(_ samples: [Float]) -> Float {
    zip(samples, samples.dropFirst()).map { abs($1 - $0) }.max() ?? 0
}

@Test
func quietFadesOutAndBackWithoutClicksOrLosingTime() throws {
    let ring = try #require(PCMRing(maximumLimitFrames: 4_800))
    ring.setActive(true)
    var heard = renderOnes(ring, at: 0)
    ring.setQuiet(true)
    heard += renderOnes(ring, at: 480) + renderOnes(ring, at: 960)
    #expect(heard.last == 0 && ring.bufferedFrames == 0)
    ring.setQuiet(false)
    heard += renderOnes(ring, at: 1_440) + renderOnes(ring, at: 1_920)
    #expect(heard.first == 1 && heard.last == 1)
    #expect(largestStep(heard) < 0.003)
    #expect(ring.statistics.deviceRestarts == 0)
}

@Test
func repeatedDeviceRestartsStaySilentThenFadeIn() throws {
    let ring = try #require(PCMRing(maximumLimitFrames: 4_800))
    ring.setActive(true)
    #expect(renderOnes(ring, at: 0).allSatisfy { $0 == 1 })
    #expect(renderOnes(ring, at: 9_000).allSatisfy { $0 == 0 })
    #expect(renderOnes(ring, at: 20).allSatisfy { $0 == 0 })
    let recovery = (1...4).flatMap { renderOnes(ring, at: 20 + Double($0) * 480) }
    #expect(recovery.prefix(960).allSatisfy { $0 == 0 })
    #expect(recovery.last == 1 && largestStep(recovery) < 0.003)
    #expect(ring.statistics.deviceRestarts == 2)
}
