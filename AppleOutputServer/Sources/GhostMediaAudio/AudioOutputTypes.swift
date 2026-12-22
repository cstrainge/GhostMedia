import Foundation

/// The route currently being played. Writers must produce audio at `sampleRate` and
/// pass `epoch` back with each write, so audio made for an old route is never played
/// on a new one.
public struct AudioOutputRoute: Equatable, Sendable {
    public let epoch: UInt64
    public let sampleRate: Double
    /// Frames the device takes at once.
    public let deviceBufferFrames: Int
    /// Device, stream, safety-offset and device-buffer latency reported by Core Audio,
    /// or nil if any part of it is unavailable.
    public let deviceLatencyFrames: Int?
}

public enum AudioOutputState: Equatable, Sendable {
    case stopped
    case running(AudioOutputRoute)
    /// Started, but there is no usable output. Playback resumes on a route change.
    case unavailable(AudioOutputError)
}

public enum AudioOutputError: Error, Equatable, Sendable {
    case noDefaultDevice
    case unsupportedSampleRate(Double)
    case componentUnavailable
    case ringAllocationFailed
    case coreAudio(operation: String, status: OSStatus)
}

public enum AudioWriteResult: Equatable, Sendable {
    case written
    /// The route changed or stopped. Discard this audio and reprime on the new route.
    case staleRoute
    /// The block has an odd sample count or is longer than the ring.
    case invalidBlock
}
