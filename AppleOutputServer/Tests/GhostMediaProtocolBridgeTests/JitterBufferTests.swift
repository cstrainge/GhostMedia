import Foundation
import GhostMediaProtocolBridge
import Testing

private func payload(_ value: Int16) -> Data {
    var data = Data()
    for _ in 0..<JitterBuffer.blockSamples {
        withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) }
    }
    return data
}

@Test
func jitterBufferPrimesPlaysAndConcealsThroughSwift() throws {
    let jitter = try JitterBuffer(playoutTargetMilliseconds: 15)
    try jitter.start(nowNanoseconds: 0)
    var output = [Int16](repeating: 0, count: JitterBuffer.blockSamples)
    func pull() throws -> JitterPullResult {
        try output.withUnsafeMutableBufferPointer { try jitter.pull(into: $0, nowNanoseconds: 0) }
    }

    #expect(try jitter.insert(mediaTimestamp: 480, payload: payload(-300), nowNanoseconds: 0) == .accepted)
    #expect(try jitter.insert(mediaTimestamp: 480, payload: payload(1), nowNanoseconds: 0) == .duplicate)
    #expect(try pull() == .none)
    #expect(try jitter.insert(mediaTimestamp: 960, payload: payload(400), nowNanoseconds: 0) == .accepted)
    #expect(try pull() == .audio(mediaTimestamp: 480))
    #expect(output.allSatisfy { $0 == -300 })
    #expect(try pull() == .concealed(mediaTimestamp: 720))
    #expect(try pull() == .audio(mediaTimestamp: 960))
    #expect(try jitter.insert(mediaTimestamp: 720, payload: payload(1), nowNanoseconds: 0) == .late)

    let metrics = try jitter.metrics()
    #expect(metrics.isPlaying)
    #expect(metrics.targetFrames == 720)
    #expect(metrics.concealedPackets == 1)
    #expect(metrics.latePackets == 1)
}

@Test
func jitterBufferRejectsInvalidInputThroughSwift() throws {
    #expect(throws: ProtocolCoreError.self) { try JitterBuffer(playoutTargetMilliseconds: 14) }
    let jitter = try JitterBuffer(playoutTargetMilliseconds: 30)
    #expect(throws: ProtocolCoreError.self) {
        try jitter.insert(mediaTimestamp: 0, payload: payload(1), nowNanoseconds: 0)
    }
    try jitter.start(nowNanoseconds: 0)
    #expect(throws: ProtocolCoreError.self) {
        try jitter.insert(mediaTimestamp: 0, payload: Data(count: 959), nowNanoseconds: 0)
    }
}
