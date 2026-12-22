import Foundation
import GhostMediaAudio
import Testing

private func feed(
    _ packetizer: inout MicrophonePacketizer, _ samples: [Float]
) -> [MicrophonePacket] {
    var packets: [MicrophonePacket] = []
    samples.withUnsafeBufferPointer { packetizer.append($0) { packets.append($0) } }
    return packets
}

@Test
func packetsAreExactRegardlessOfDeviceBlockSize() {
    let ramp = (0..<2_400).map { Float($0) / 4_800 }
    var whole = MicrophonePacketizer(firstTimestamp: 1_000)
    var pieces = whole
    let expected = feed(&whole, ramp)
    var actual: [MicrophonePacket] = []
    for start in stride(from: 0, to: ramp.count, by: 171) {
        actual += feed(&pieces, Array(ramp[start..<min(start + 171, ramp.count)]))
    }
    #expect(actual == expected)
    #expect(expected.map(\.timestamp) == (0..<10).map { 1_000 + $0 * 240 })
    #expect(expected.allSatisfy { $0.payload.count == 480 })
}

@Test
func samplesClampAndStayLittleEndian() {
    var packetizer = MicrophonePacketizer(firstTimestamp: 0)
    let packets = feed(&packetizer, [2, -2, .nan, 0.5] + [Float](repeating: 0, count: 236))
    #expect(Array(packets[0].payload.prefix(8)) == [0xff, 0x7f, 0x01, 0x80, 0, 0, 0x00, 0x40])
}

@Test
func mutedAudioIsNeverSentButTimeAdvances() {
    var packetizer = MicrophonePacketizer(firstTimestamp: 0)
    let tone = [Float](repeating: 0.5, count: 240)
    #expect(feed(&packetizer, tone).map(\.timestamp) == [0])
    // Muting halfway through a packet drops all of that packet.
    #expect(feed(&packetizer, Array(tone.prefix(120))).isEmpty)
    packetizer.isMuted = true
    #expect(feed(&packetizer, tone).isEmpty)
    packetizer.isMuted = false
    // The packet in progress began while muted, so it is dropped as well.
    #expect(feed(&packetizer, Array(tone.prefix(120))).isEmpty)
    #expect(feed(&packetizer, tone).map(\.timestamp) == [720])
}

@Test
func lostFramesAndRestartsMoveForward() {
    var packetizer = MicrophonePacketizer(firstTimestamp: 0)
    let tone = [Float](repeating: 0.5, count: 240)
    _ = feed(&packetizer, tone)
    packetizer.skip(frames: 480)
    #expect(feed(&packetizer, tone).map(\.timestamp) == [720])
    _ = feed(&packetizer, Array(tone.prefix(100)))
    let restart = packetizer.restart()
    #expect(restart > 960)
    #expect(feed(&packetizer, tone).map(\.timestamp) == [restart])
}
