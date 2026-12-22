#if os(macOS)
import Foundation
import GhostMediaAppleCore
import GhostMediaAudio

/// Applies the owner's permission and mute to a capture device. Both take effect at once;
/// closing the device follows on a private queue, so no caller waits for Core Audio.
public final class LiveMicrophone: MicrophoneSource, @unchecked Sendable {
    private let capture: any MicrophoneCapture
    private let queue = DispatchQueue(label: "GhostMedia.LiveMicrophone", qos: .userInitiated)
    private let lock = NSLock()

    // Guarded by lock.
    private var permitted = false
    private var muted = false
    private var session: UInt64 = 0
    private var firstTimestamp: UInt64?  // Nil while not running.
    private var packetizer = MicrophonePacketizer(firstTimestamp: 0)
    private var onChange: @Sendable () -> Void = {}

    public init(capture: any MicrophoneCapture = AppleMicrophoneCapture()) { self.capture = capture }

    public var status: MicrophoneStatus {
        lock.withLock {
            MicrophoneStatus(isAllowed: permitted, isMuted: muted, isLive: firstTimestamp != nil)
        }
    }
    public var isPermitted: Bool { lock.withLock { permitted } }
    public var isRunning: Bool { lock.withLock { firstTimestamp != nil } }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    public func setPermitted(_ isPermitted: Bool) {
        lock.withLock { permitted = isPermitted }
        if isPermitted { notify() } else { stop() }
    }

    public func setMuted(_ isMuted: Bool) {
        lock.withLock {
            muted = isMuted
            packetizer.isMuted = isMuted
        }
        notify()
    }

    public func start(deliver: @escaping @Sendable (MicrophonePacket) -> Void) throws -> UInt64 {
        let (current, first, isNew) = try lock.withLock { () -> (UInt64, UInt64, Bool) in
            guard permitted else { throw MicrophoneCaptureError.notAuthorized }
            if let firstTimestamp { return (session, firstTimestamp, false) }
            session += 1
            let first = packetizer.restart()
            firstTimestamp = first
            return (session, first, true)
        }
        guard isNew else { return first }
        do {
            try queue.sync {
                try capture.start { [weak self] samples, lost in
                    self?.receive(samples, lost: lost, session: current, deliver: deliver)
                }
            }
        } catch {
            endSession(current)
            throw error
        }
        // Permission may have been withdrawn while the device was opening.
        guard lock.withLock({ session == current && firstTimestamp != nil }) else {
            throw MicrophoneCaptureError.notAuthorized
        }
        notify()
        return first
    }

    public func stop() {
        endSession(nil)
        queue.async { [self] in
            // A new session may have begun; it opened the device after this point.
            if !isRunning { capture.stop() }
        }
        notify()
    }

    private func endSession(_ expected: UInt64?) {
        lock.withLock {
            if expected == nil || expected == session { firstTimestamp = nil }
        }
    }

    private func receive(
        _ samples: UnsafeBufferPointer<Float>, lost: Int, session: UInt64,
        deliver: (MicrophonePacket) -> Void
    ) {
        // Delivered under the lock, so that nothing follows a stop, mute, or withdrawal.
        lock.withLock {
            guard self.session == session, firstTimestamp != nil, permitted else { return }
            packetizer.skip(frames: lost)
            packetizer.append(samples, emit: deliver)
        }
    }

    private func notify() { lock.withLock { onChange }() }
}
#endif
