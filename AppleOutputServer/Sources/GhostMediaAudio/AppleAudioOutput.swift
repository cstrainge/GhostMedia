#if os(macOS)
import AudioToolbox
import CoreAudio
import Foundation
import GhostMediaAudioRealtime

/// The route currently being played. Writers must produce audio at `sampleRate` and
/// pass `epoch` back with each write, so audio made for an old route is never played
/// on a new one.
public struct AudioOutputRoute: Equatable, Sendable {
    public let epoch: UInt64
    public let sampleRate: Double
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

/// Plays interleaved stereo float audio on the macOS system-default output, following
/// changes to the default device and its sample rate. It exposes no device list and no
/// way to choose a device.
///
/// `lock` guards the route and the ring's producer side. The real-time callback never
/// takes it. Audio unit work happens on `queue`.
public final class AppleAudioOutput: @unchecked Sendable {
    public static let ringMilliseconds = 100
    static let supportedSampleRates = 8_000.0...384_000.0

    private let ring: PCMRing
    private let queue = DispatchQueue(label: "GhostMedia.AppleAudioOutput")
    private let lock = NSLock()
    private let onStateChange: @Sendable (AudioOutputState) -> Void

    // Guarded by lock.
    private var currentState = AudioOutputState.stopped

    // Confined to queue.
    private var isStarted = false
    private var unit: AudioUnit?
    private var deviceID = AudioObjectID(kAudioObjectUnknown)
    private var nextEpoch: UInt64 = 1
    private var systemListeners: [PropertyListener] = []
    private var rateListener: PropertyListener?

    /// `onStateChange` runs on a private queue and must not call `start` or `stop`.
    public init(onStateChange: @escaping @Sendable (AudioOutputState) -> Void = { _ in }) throws {
        let maximum = Self.ringFrames(sampleRate: Self.supportedSampleRates.upperBound)
        guard let ring = PCMRing(maximumLimitFrames: maximum) else {
            throw AudioOutputError.ringAllocationFailed
        }
        self.ring = ring
        self.onStateChange = onStateChange
    }

    deinit {
        // Listener blocks hold self weakly, so nothing else can be using this state.
        removeListeners()
        disposeUnit()
    }

    public var state: AudioOutputState { lock.withLock { currentState } }
    public var bufferedFrames: Int { ring.bufferedFrames }
    public var statistics: AudioOutputStatistics { ring.statistics }

    /// Opens the default output. It plays silence until `beginPlayout`. If no output is
    /// usable the state becomes `unavailable` and a later route change retries.
    @discardableResult
    public func start() -> AudioOutputState {
        queue.sync {
            if !isStarted {
                isStarted = true
                addSystemListeners()
                rebuild()
            }
            return state
        }
    }

    public func stop() {
        queue.sync {
            guard isStarted else { return }
            isStarted = false
            removeListeners()
            publish(.stopped)
            disposeUnit()
        }
    }

    public func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        withRoute(epoch: epoch) { ring.write(samples) ? .written : .invalidBlock } ?? .staleRoute
    }

    /// Starts consuming buffered audio. Call once the playout target is buffered.
    /// Returns false if the route has changed.
    public func beginPlayout(epoch: UInt64) -> Bool {
        withRoute(epoch: epoch) { ring.setActive(true) } != nil
    }

    /// Discards buffered audio and returns to silence until the next `beginPlayout`.
    public func flush(epoch: UInt64) -> Bool {
        withRoute(epoch: epoch) { ring.flush() } != nil
    }

    static func ringFrames(sampleRate: Double) -> UInt32 {
        UInt32((sampleRate * Double(ringMilliseconds) / 1_000).rounded(.up))
    }

    private func withRoute<Result>(epoch: UInt64, _ body: () -> Result) -> Result? {
        lock.withLock {
            guard case .running(let route) = currentState, route.epoch == epoch else { return nil }
            return body()
        }
    }

    // MARK: - Queue-confined

    /// Flushes with the state change, so no write for the old route can follow it.
    private func publish(_ state: AudioOutputState, ringLimit: UInt32? = nil) {
        lock.withLock {
            currentState = state
            ring.flush()
            if let ringLimit { _ = ring.setLimit(ringLimit) }
        }
        onStateChange(state)
    }

    private func routeMayHaveChanged(force: Bool) {
        guard isStarted else { return }
        // One change often arrives as several notifications.
        if !force, case .running(let route) = state,
           let device = try? defaultOutputDevice(), device == deviceID,
           let rate = try? nominalSampleRate(of: device), rate == route.sampleRate {
            return
        }
        rebuild()
    }

    private func rebuild() {
        // Invalidate the old route before its unit goes away.
        lock.withLock {
            if case .running = currentState { currentState = .stopped }
            ring.flush()
        }
        disposeUnit()
        rateListener?.remove()
        rateListener = nil

        do {
            let device = try defaultOutputDevice()
            deviceID = device
            // Listen before reading the rate, so a change in between is not missed.
            rateListener = listen(to: device, kAudioDevicePropertyNominalSampleRate)
            let rate = try nominalSampleRate(of: device)
            guard Self.supportedSampleRates.contains(rate) else {
                throw AudioOutputError.unsupportedSampleRate(rate)
            }
            let newUnit = try makeUnit(device: device, sampleRate: rate)
            unit = newUnit
            let route = AudioOutputRoute(
                epoch: nextEpoch,
                sampleRate: rate,
                deviceLatencyFrames: latencyFrames(of: device)
            )
            nextEpoch += 1
            try check(AudioOutputUnitStart(newUnit), "start output")
            publish(.running(route), ringLimit: Self.ringFrames(sampleRate: rate))
        } catch {
            disposeUnit()
            publish(.unavailable(
                error as? AudioOutputError ?? .coreAudio(operation: "open output", status: -1)
            ))
        }
    }

    private func makeUnit(device: AudioObjectID, sampleRate: Double) throws -> AudioUnit {
        var description = AudioComponentDescription(
            componentType: kAudioUnitType_Output,
            componentSubType: kAudioUnitSubType_HALOutput,
            componentManufacturer: kAudioUnitManufacturer_Apple,
            componentFlags: 0,
            componentFlagsMask: 0
        )
        guard let component = AudioComponentFindNext(nil, &description) else {
            throw AudioOutputError.componentUnavailable
        }
        var instance: AudioUnit?
        try check(AudioComponentInstanceNew(component, &instance), "create output unit")
        guard let unit = instance else { throw AudioOutputError.componentUnavailable }

        do {
            var device = device
            try check(AudioUnitSetProperty(
                unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
                &device, UInt32(MemoryLayout<AudioObjectID>.size)
            ), "select default device")

            // Matching the device rate keeps sample-rate conversion off the callback.
            let frameBytes = UInt32(2 * MemoryLayout<Float>.size)
            var format = AudioStreamBasicDescription(
                mSampleRate: sampleRate,
                mFormatID: kAudioFormatLinearPCM,
                mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked
                    | kAudioFormatFlagsNativeEndian,
                mBytesPerPacket: frameBytes,
                mFramesPerPacket: 1,
                mBytesPerFrame: frameBytes,
                mChannelsPerFrame: 2,
                mBitsPerChannel: 32,
                mReserved: 0
            )
            try check(AudioUnitSetProperty(
                unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                &format, UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
            ), "set stream format")

            var callback = AURenderCallbackStruct(
                inputProc: gm_audio_ring_render,
                inputProcRefCon: UnsafeMutableRawPointer(ring.handle)
            )
            try check(AudioUnitSetProperty(
                unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0,
                &callback, UInt32(MemoryLayout<AURenderCallbackStruct>.size)
            ), "set render callback")
            try check(AudioUnitInitialize(unit), "initialize output unit")
            return unit
        } catch {
            AudioComponentInstanceDispose(unit)
            throw error
        }
    }

    private func disposeUnit() {
        guard let unit else { return }
        self.unit = nil
        AudioOutputUnitStop(unit)
        AudioUnitUninitialize(unit)
        AudioComponentInstanceDispose(unit)
    }

    // MARK: - Route notifications

    private func addSystemListeners() {
        let system = AudioObjectID(kAudioObjectSystemObject)
        systemListeners = [
            listen(to: system, kAudioHardwarePropertyDefaultOutputDevice),
            listen(to: system, kAudioHardwarePropertyServiceRestarted, force: true),
        ].compactMap { $0 }
    }

    private func removeListeners() {
        systemListeners.forEach { $0.remove() }
        systemListeners = []
        rateListener?.remove()
        rateListener = nil
    }

    private func listen(
        to object: AudioObjectID,
        _ selector: AudioObjectPropertySelector,
        force: Bool = false
    ) -> PropertyListener? {
        PropertyListener(object: object, selector: selector, queue: queue) { [weak self] in
            self?.routeMayHaveChanged(force: force)
        }
    }
}

private final class PropertyListener {
    private let object: AudioObjectID
    private var address: AudioObjectPropertyAddress
    private let queue: DispatchQueue
    private let block: AudioObjectPropertyListenerBlock

    init?(
        object: AudioObjectID,
        selector: AudioObjectPropertySelector,
        queue: DispatchQueue,
        handler: @escaping () -> Void
    ) {
        self.object = object
        self.address = propertyAddress(selector)
        self.queue = queue
        self.block = { _, _ in handler() }
        guard AudioObjectAddPropertyListenerBlock(object, &address, queue, block) == noErr else {
            return nil
        }
    }

    func remove() {
        AudioObjectRemovePropertyListenerBlock(object, &address, queue, block)
    }
}

// MARK: - Core Audio queries

private func check(_ status: OSStatus, _ operation: String) throws {
    guard status == noErr else {
        throw AudioOutputError.coreAudio(operation: operation, status: status)
    }
}

private func propertyAddress(
    _ selector: AudioObjectPropertySelector,
    scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal
) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain
    )
}

private func property<Value: BitwiseCopyable>(
    _ object: AudioObjectID,
    _ selector: AudioObjectPropertySelector,
    scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal,
    initial: Value
) throws -> Value {
    var address = propertyAddress(selector, scope: scope)
    var value = initial
    var size = UInt32(MemoryLayout<Value>.size)
    try check(AudioObjectGetPropertyData(object, &address, 0, nil, &size, &value), "read property")
    return value
}

private func defaultOutputDevice() throws -> AudioObjectID {
    let device = try property(
        AudioObjectID(kAudioObjectSystemObject),
        kAudioHardwarePropertyDefaultOutputDevice,
        initial: AudioObjectID(kAudioObjectUnknown)
    )
    guard device != kAudioObjectUnknown else { throw AudioOutputError.noDefaultDevice }
    return device
}

private func nominalSampleRate(of device: AudioObjectID) throws -> Double {
    try property(device, kAudioDevicePropertyNominalSampleRate, initial: Double(0))
}

private func latencyFrames(of device: AudioObjectID) -> Int? {
    let output = kAudioObjectPropertyScopeOutput
    var address = propertyAddress(kAudioDevicePropertyStreams, scope: output)
    var size: UInt32 = 0
    guard AudioObjectGetPropertyDataSize(device, &address, 0, nil, &size) == noErr,
          size >= UInt32(MemoryLayout<AudioObjectID>.size) else { return nil }
    var streams = [AudioObjectID](
        repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.size
    )
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &streams) == noErr,
          let stream = streams.first else { return nil }
    do {
        let parts = try [
            property(device, kAudioDevicePropertyLatency, scope: output, initial: UInt32(0)),
            property(device, kAudioDevicePropertySafetyOffset, scope: output, initial: UInt32(0)),
            property(device, kAudioDevicePropertyBufferFrameSize, initial: UInt32(0)),
            property(stream, kAudioStreamPropertyLatency, initial: UInt32(0)),
        ]
        return parts.reduce(0) { $0 + Int($1) }
    } catch {
        return nil
    }
}
#endif
