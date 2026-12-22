#if os(macOS)
import AudioToolbox
import AVFoundation
import Foundation
import GhostMediaAudioRealtime

public enum MicrophoneCaptureError: Error, Equatable, Sendable {
    /// macOS has not granted this app the microphone.
    case notAuthorized
    case unavailable(operation: String, status: OSStatus)
}

/// A source of 48 kHz mono audio.
public protocol MicrophoneCapture: AnyObject, Sendable {
    /// Opens the device, or replaces `onSamples` if it is open. `onSamples` runs on a private queue, with the number of frames
    /// lost just before these samples.
    func start(
        onSamples: @escaping @Sendable (UnsafeBufferPointer<Float>, _ lostFrames: Int) -> Void
    ) throws
    /// Closes the device. `onSamples` is not called after this returns.
    func stop()
}

/// The system-default microphone through Apple's voice processing, which removes what
/// this Mac's own speakers are playing.
public final class AppleMicrophoneCapture: MicrophoneCapture, @unchecked Sendable {
    private static let sampleRate = 48_000.0
    private static let ringFrames: UInt32 = 9_600  // 200 ms

    private let queue = DispatchQueue(label: "GhostMedia.Microphone", qos: .userInteractive)

    // Confined to queue.
    private var onSamples: (@Sendable (UnsafeBufferPointer<Float>, Int) -> Void)?
    private var ring: PCMRing?
    private var unit: AudioUnit?
    private var tap: OpaquePointer?
    private var timer: (any DispatchSourceTimer)?
    private var listeners: [(AudioObjectPropertySelector, AudioObjectPropertyListenerBlock)] = []
    private var stereo = [Float](repeating: 0, count: Int(ringFrames) * 2)
    private var mono = [Float](repeating: 0, count: Int(ringFrames))
    private var reportedLoss: UInt64 = 0
    /// When a device change closed the old device.
    private var closedAt: DispatchTime?

    public init() {}

    deinit { close() }

    public func start(
        onSamples: @escaping @Sendable (UnsafeBufferPointer<Float>, Int) -> Void
    ) throws {
        try queue.sync {
            guard self.onSamples == nil else {
                self.onSamples = onSamples
                return
            }
            guard AVCaptureDevice.authorizationStatus(for: .audio) == .authorized else {
                throw MicrophoneCaptureError.notAuthorized
            }
            try open()
            self.onSamples = onSamples
            addListeners()
        }
    }

    public func stop() {
        queue.sync {
            onSamples = nil
            closedAt = nil
            removeListeners()
            close()
        }
    }

    // MARK: - Queue-confined

    private func open() throws {
        func check(_ status: OSStatus, _ operation: String) throws {
            guard status == noErr else {
                throw MicrophoneCaptureError.unavailable(operation: operation, status: status)
            }
        }
        guard let ring = PCMRing(maximumLimitFrames: Self.ringFrames) else {
            throw MicrophoneCaptureError.unavailable(operation: "allocate buffer", status: -1)
        }
        _ = ring.setLimit(Self.ringFrames)
        ring.setActive(true)
        self.ring = ring
        reportedLoss = 0

        var description = AudioComponentDescription(
            componentType: kAudioUnitType_Output,
            componentSubType: kAudioUnitSubType_VoiceProcessingIO,
            componentManufacturer: kAudioUnitManufacturer_Apple,
            componentFlags: 0, componentFlagsMask: 0
        )
        do {
            guard let component = AudioComponentFindNext(nil, &description) else {
                throw MicrophoneCaptureError.unavailable(operation: "find voice unit", status: -1)
            }
            try check(AudioComponentInstanceNew(component, &unit), "create voice unit")
            guard let unit else {
                throw MicrophoneCaptureError.unavailable(operation: "create voice unit", status: -1)
            }
            func set<Value>(
                _ value: Value, _ property: AudioUnitPropertyID, _ scope: AudioUnitScope,
                _ element: AudioUnitElement, _ operation: String
            ) throws {
                var value = value
                try check(AudioUnitSetProperty(
                    unit, property, scope, element, &value, UInt32(MemoryLayout<Value>.size)
                ), operation)
            }
            let format = AudioStreamBasicDescription(
                mSampleRate: Self.sampleRate, mFormatID: kAudioFormatLinearPCM,
                mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked
                    | kAudioFormatFlagsNativeEndian,
                mBytesPerPacket: 4, mFramesPerPacket: 1, mBytesPerFrame: 4,
                mChannelsPerFrame: 1, mBitsPerChannel: 32, mReserved: 0
            )
            // Bus 1 is the microphone and bus 0 the speakers, which this unit leaves silent.
            try set(UInt32(1), kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, "enable input")
            try set(format, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, "set input format")
            try set(format, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, "set output format")
            // Keep the client's own audio as loud as macOS allows during capture.
            try set(
                AUVoiceIOOtherAudioDuckingConfiguration(mEnableAdvancedDucking: false, mDuckingLevel: .min),
                kAUVoiceIOProperty_OtherAudioDuckingConfiguration, kAudioUnitScope_Global, 0, "set ducking"
            )
            guard let tap = gm_microphone_tap_create(unit, ring.handle) else {
                throw MicrophoneCaptureError.unavailable(operation: "allocate tap", status: -1)
            }
            self.tap = tap
            try set(
                AURenderCallbackStruct(
                    inputProc: gm_microphone_tap_input, inputProcRefCon: UnsafeMutableRawPointer(tap)
                ),
                kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, "set input callback"
            )
            try set(
                AURenderCallbackStruct(
                    inputProc: gm_silence_render, inputProcRefCon: UnsafeMutableRawPointer(tap)
                ),
                kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, "set silent output"
            )
            try check(AudioUnitInitialize(unit), "initialize voice unit")
            try check(AudioOutputUnitStart(unit), "start voice unit")
        } catch {
            close()
            throw error
        }

        let timer = DispatchSource.makeTimerSource(queue: queue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(5), leeway: .milliseconds(1))
        timer.setEventHandler { [weak self] in self?.drain() }
        self.timer = timer
        timer.resume()
    }

    private func close() {
        timer?.cancel()
        timer = nil
        if let unit {
            AudioOutputUnitStop(unit)
            AudioUnitUninitialize(unit)
            AudioComponentInstanceDispose(unit)
        }
        unit = nil
        if let tap { gm_microphone_tap_destroy(tap) }
        tap = nil
        ring = nil
    }

    private func drain() {
        guard let ring, let tap, let onSamples else { return }
        let frames = min(ring.bufferedFrames, mono.count)
        guard frames > 0 else { return }
        _ = stereo.withUnsafeMutableBufferPointer {
            gm_audio_ring_read(ring.handle, $0.baseAddress!, UInt32(frames))
        }
        for frame in 0..<frames { mono[frame] = stereo[frame * 2] }

        let loss = gm_microphone_tap_lost_frames(tap) + ring.statistics.overflowFrames
        var lost = Int(loss - reportedLoss)
        reportedLoss = loss
        if let closedAt {
            let gap = DispatchTime.now().uptimeNanoseconds - closedAt.uptimeNanoseconds
            lost += max(0, Int(Double(gap) / 1e9 * Self.sampleRate) - frames)
            self.closedAt = nil
        }
        mono.withUnsafeBufferPointer { onSamples(UnsafeBufferPointer(rebasing: $0.prefix(frames)), lost) }
    }

    /// Reopens on the new default device. If that fails, a later change retries.
    private func deviceChanged() {
        guard onSamples != nil else { return }
        if closedAt == nil { closedAt = .now() }
        close()
        try? open()
    }

    private func addListeners() {
        let selectors = [
            kAudioHardwarePropertyDefaultInputDevice, kAudioHardwarePropertyDefaultOutputDevice,
            kAudioHardwarePropertyServiceRestarted,
        ]
        for selector in selectors {
            let block: AudioObjectPropertyListenerBlock = { [weak self] _, _ in self?.deviceChanged() }
            var address = Self.address(selector)
            if AudioObjectAddPropertyListenerBlock(
                AudioObjectID(kAudioObjectSystemObject), &address, queue, block
            ) == noErr { listeners.append((selector, block)) }
        }
    }

    private func removeListeners() {
        for (selector, block) in listeners {
            var address = Self.address(selector)
            AudioObjectRemovePropertyListenerBlock(
                AudioObjectID(kAudioObjectSystemObject), &address, queue, block
            )
        }
        listeners = []
    }

    private static func address(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
    }
}
#endif
