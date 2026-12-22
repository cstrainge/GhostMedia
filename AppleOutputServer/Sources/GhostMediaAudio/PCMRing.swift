import GhostMediaAudioRealtime

public struct AudioOutputStatistics: Equatable, Sendable {
    public let callbacks: UInt64
    public let renderedFrames: UInt64
    public let underflowEvents: UInt64
    public let underflowFrames: UInt64
    public let overflowFrames: UInt64
    /// Times the device's clock jumped, as when macOS restarts it.
    public let deviceRestarts: UInt64
}

/// Owns the preallocated ring read by the real-time callback. Producer-side calls
/// must be serialized by the owner.
final class PCMRing: @unchecked Sendable {
    let handle: OpaquePointer

    init?(maximumLimitFrames: UInt32) {
        guard let handle = gm_audio_ring_create(maximumLimitFrames) else { return nil }
        self.handle = handle
    }

    deinit {
        gm_audio_ring_destroy(handle)
    }

    var bufferedFrames: Int { Int(gm_audio_ring_buffered_frames(handle)) }

    var statistics: AudioOutputStatistics {
        var raw = gm_audio_ring_stats()
        gm_audio_ring_get_stats(handle, &raw)
        return AudioOutputStatistics(
            callbacks: raw.callbacks,
            renderedFrames: raw.rendered_frames,
            underflowEvents: raw.underflow_events,
            underflowFrames: raw.underflow_frames,
            overflowFrames: raw.overflow_frames,
            deviceRestarts: raw.device_restarts
        )
    }

    func setLimit(_ frames: UInt32) -> Bool { gm_audio_ring_set_limit(handle, frames) }
    func setActive(_ active: Bool) { gm_audio_ring_set_active(handle, active) }
    func setQuiet(_ quiet: Bool) { gm_audio_ring_set_quiet(handle, quiet) }
    func flush() { gm_audio_ring_flush(handle) }

    /// `samples` is interleaved stereo; its count must be even.
    func write(_ samples: UnsafeBufferPointer<Float>) -> Bool {
        guard samples.count.isMultiple(of: 2), let frames = UInt32(exactly: samples.count / 2) else {
            return false
        }
        guard let base = samples.baseAddress else { return true }
        return gm_audio_ring_write(handle, base, frames)
    }
}
