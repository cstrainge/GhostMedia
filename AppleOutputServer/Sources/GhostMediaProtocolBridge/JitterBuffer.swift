import Foundation
import GhostMediaCore

public enum JitterInsertResult: Equatable, Sendable {
    case accepted
    case duplicate
    case late
    case early
    /// Accepted after a gap over 120 ms, which discarded the older audio.
    case discontinuity
}

public enum JitterPullResult: Equatable, Sendable {
    /// Idle or still priming.
    case none
    case audio(mediaTimestamp: UInt64)
    case concealed(mediaTimestamp: UInt64)
    /// 120 ms was concealed in a row, so priming restarted.
    case repriming
    /// The playout target was not reached in 500 ms, so priming restarted.
    case primeTimeout
}

public struct JitterMetrics: Equatable, Sendable {
    public let isPlaying: Bool
    public let targetFrames: Int
    public let bufferedFrames: Int
    public let acceptedPackets: UInt64
    public let duplicatePackets: UInt64
    public let latePackets: UInt64
    public let earlyPackets: UInt64
    public let playedPackets: UInt64
    public let concealedPackets: UInt64
    public let reprimes: UInt64
    public let primeTimeouts: UInt64
}

/// The shared core's PCM playout buffer. It preallocates its storage and is not
/// thread-safe: confine it to one worker, never the audio callback.
public final class JitterBuffer {
    /// Interleaved stereo samples produced by each successful pull.
    public static let blockSamples = Int(GM_JITTER_BLOCK_SAMPLES)
    public static let blockFrames = blockSamples / 2

    private let buffer: UnsafeMutablePointer<gm_jitter_buffer>
    private let storage: UnsafeMutablePointer<Int16>

    /// Creates a buffer for the baseline 48 kHz stereo PCM profile.
    public init(playoutTargetMilliseconds: UInt32) throws {
        let storageCount = Int(GM_JITTER_MAX_PACKETS) * Self.blockSamples
        buffer = .allocate(capacity: 1)
        buffer.initialize(to: gm_jitter_buffer())
        buffer.pointee.struct_size = MemoryLayout<gm_jitter_buffer>.size
        storage = .allocate(capacity: storageCount)
        storage.initialize(repeating: 0, count: storageCount)

        var profile = gm_audio_profile()
        profile.struct_size = MemoryLayout<gm_audio_profile>.size
        profile.abi_version = GM_ABI_VERSION
        profile.codec = GM_AUDIO_CODEC_PCM_S16LE.rawValue
        profile.sample_rate_hz = GM_AUDIO_SAMPLE_RATE_HZ
        profile.channels = 2
        profile.frames_per_packet = UInt16(Self.blockFrames)
        profile.channel_layout = GM_CHANNEL_LAYOUT_STEREO.rawValue
        profile.packet_interval_us = 5_000
        profile.payload_bytes = GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES
        try Self.check(
            gm_jitter_buffer_init(
                buffer, &profile, playoutTargetMilliseconds, storage, storageCount
            ),
            "gm_jitter_buffer_init"
        )
    }

    deinit {
        buffer.deallocate()
        storage.deallocate()
    }

    /// Discards buffered audio and primes. Call for `stream.start` and route changes.
    public func start(nowNanoseconds: UInt64) throws {
        try Self.check(gm_jitter_buffer_start(buffer, nowNanoseconds), "gm_jitter_buffer_start")
    }

    public func stop() throws {
        try Self.check(gm_jitter_buffer_stop(buffer), "gm_jitter_buffer_stop")
    }

    /// `payload` must come from an authenticated packet.
    public func insert(
        mediaTimestamp: UInt64,
        payload: Data,
        nowNanoseconds: UInt64
    ) throws -> JitterInsertResult {
        var result: UInt32 = 0
        let status = payload.withUnsafeBytes { bytes in
            gm_jitter_buffer_insert(
                buffer,
                mediaTimestamp,
                gm_bytes(
                    data: bytes.bindMemory(to: UInt8.self).baseAddress,
                    size: bytes.count
                ),
                nowNanoseconds,
                &result
            )
        }
        try Self.check(status, "gm_jitter_buffer_insert")
        switch result {
        case GM_JITTER_INSERT_ACCEPTED.rawValue: return .accepted
        case GM_JITTER_INSERT_DUPLICATE.rawValue: return .duplicate
        case GM_JITTER_INSERT_LATE.rawValue: return .late
        case GM_JITTER_INSERT_EARLY.rawValue: return .early
        case GM_JITTER_INSERT_DISCONTINUITY.rawValue: return .discontinuity
        default: throw Self.unexpected("gm_jitter_buffer_insert", result)
        }
    }

    /// Writes `blockSamples` samples to `output`, but only for `audio` and `concealed`.
    public func pull(
        into output: UnsafeMutableBufferPointer<Int16>,
        nowNanoseconds: UInt64
    ) throws -> JitterPullResult {
        var info = gm_jitter_pull_info()
        info.struct_size = MemoryLayout<gm_jitter_pull_info>.size
        try Self.check(
            gm_jitter_buffer_pull(buffer, nowNanoseconds, output.baseAddress, output.count, &info),
            "gm_jitter_buffer_pull"
        )
        switch info.kind {
        case GM_JITTER_PULL_NONE.rawValue: return .none
        case GM_JITTER_PULL_AUDIO.rawValue: return .audio(mediaTimestamp: info.media_timestamp)
        case GM_JITTER_PULL_CONCEALED.rawValue:
            return .concealed(mediaTimestamp: info.media_timestamp)
        case GM_JITTER_PULL_REPRIMING.rawValue: return .repriming
        case GM_JITTER_PULL_PRIME_TIMEOUT.rawValue: return .primeTimeout
        default: throw Self.unexpected("gm_jitter_buffer_pull", info.kind)
        }
    }

    public func metrics() throws -> JitterMetrics {
        var raw = gm_jitter_metrics()
        raw.struct_size = MemoryLayout<gm_jitter_metrics>.size
        try Self.check(gm_jitter_buffer_get_metrics(buffer, &raw), "gm_jitter_buffer_get_metrics")
        return JitterMetrics(
            isPlaying: raw.state == GM_JITTER_STATE_PLAYING.rawValue,
            targetFrames: Int(raw.target_frames),
            bufferedFrames: Int(raw.buffered_frames),
            acceptedPackets: raw.accepted_packets,
            duplicatePackets: raw.duplicate_packets,
            latePackets: raw.late_packets,
            earlyPackets: raw.early_packets,
            playedPackets: raw.played_packets,
            concealedPackets: raw.concealed_packets,
            reprimes: raw.reprimes,
            primeTimeouts: raw.prime_timeouts
        )
    }

    private static func check(_ status: gm_status, _ operation: String) throws {
        guard status == GM_OK else {
            throw ProtocolCoreError.callFailed(
                operation: operation, status: String(cString: gm_status_string(status))
            )
        }
    }

    private static func unexpected(_ operation: String, _ value: UInt32) -> ProtocolCoreError {
        .callFailed(operation: operation, status: "unexpected result \(value)")
    }
}
