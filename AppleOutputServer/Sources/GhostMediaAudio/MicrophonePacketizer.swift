import Foundation

public struct MicrophonePacket: Equatable, Sendable {
    /// Source-frame time of the first sample, in 48 kHz frames.
    public let timestamp: UInt64
    /// 240 mono frames of signed 16-bit little-endian PCM.
    public let payload: Data

    public init(timestamp: UInt64, payload: Data) {
        self.timestamp = timestamp
        self.payload = payload
    }
}

/// Cuts captured 48 kHz mono audio into 5 ms packets on a timeline that never goes back.
/// Not thread-safe; use it from one capture worker.
public struct MicrophonePacketizer: Sendable {
    public static let framesPerPacket = 240

    /// Muted audio still advances the timeline, so the receiver hears a gap as silence.
    /// A packet is dropped whole if any of it was captured while muted.
    public var isMuted = false

    private var nextTimestamp: UInt64
    private var payload = Data()
    private var isTainted = false

    public init(firstTimestamp: UInt64) {
        nextTimestamp = firstTimestamp
        payload.reserveCapacity(Self.framesPerPacket * 2)
    }

    /// Drops any partial packet and returns the first timestamp of the next recording,
    /// which is later than every packet already produced.
    public mutating func restart() -> UInt64 {
        if !payload.isEmpty { finishPacket() }
        nextTimestamp += UInt64(Self.framesPerPacket)
        return nextTimestamp
    }

    /// The first timestamp for someone who joins now: that of the next packet to begin.
    public var joiningTimestamp: UInt64 {
        nextTimestamp + (payload.isEmpty ? 0 : UInt64(Self.framesPerPacket))
    }

    /// Accounts for frames that the device lost, so later audio keeps its place in time.
    public mutating func skip(frames: Int) {
        for _ in 0..<max(0, frames) {
            isTainted = true
            append(0) { _ in }
        }
    }

    public mutating func append(
        _ samples: UnsafeBufferPointer<Float>, emit: (MicrophonePacket) -> Void
    ) {
        for sample in samples {
            if isMuted { isTainted = true }
            append(sample, emit: emit)
        }
    }

    private mutating func append(_ sample: Float, emit: (MicrophonePacket) -> Void) {
        let finite = sample.isFinite ? sample : 0
        let value = isTainted ? 0 : Int16((min(max(finite, -1), 1) * 32_767).rounded())
        withUnsafeBytes(of: value.littleEndian) { payload.append(contentsOf: $0) }
        guard payload.count == Self.framesPerPacket * 2 else { return }
        if !isTainted { emit(MicrophonePacket(timestamp: nextTimestamp, payload: payload)) }
        finishPacket()
    }

    private mutating func finishPacket() {
        payload.removeAll(keepingCapacity: true)
        isTainted = false
        nextTimestamp += UInt64(Self.framesPerPacket)
    }
}
