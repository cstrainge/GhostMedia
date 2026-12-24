#if os(macOS)
import Foundation
import GhostMediaAppleCore
import GhostMediaAudio

/// Applies the owner's permission and mute to a capture device, and gives what it records to
/// every session that has started it. Permission and mute take effect at once;
/// closing the device follows on a private queue, so no caller waits for Core Audio.
public final class LiveMicrophone: MicrophoneSource, @unchecked Sendable {
    private struct Listener {
        let first: UInt64
        let deliver: @Sendable (MicrophonePacket) -> Void
    }

    private let capture: any MicrophoneCapture
    private let queue = DispatchQueue(label: "GhostMedia.LiveMicrophone", qos: .userInitiated)
    private let lock = NSLock()
    /// Time for the output to fade before the device closes, and for macOS to settle after
    /// it opens or closes.
    private static let fadeSeconds = 0.03
    private static let settleSeconds = 0.15
    /// Opening takes about 0.8 s, and was seen to disturb the speakers from about 0.37 s.
    private static let openingLeadSeconds = 0.25
    // Confined to queue.
    private var isOpen = false
    private var deviceChanges = 0

    // Guarded by lock.
    private var permitted = false
    private var grants = 0
    private var muted = false
    private var listeners: [Data: Listener] = [:]  // By session. Empty while not running.
    private var packetizer = MicrophonePacketizer(firstTimestamp: 0)
    private var onChange: @Sendable () -> Void = {}
    private var onDeviceChange: @Sendable (Bool) -> Void = { _ in }

    public init(capture: any MicrophoneCapture = AppleMicrophoneCapture()) { self.capture = capture }

    public var status: MicrophoneStatus {
        lock.withLock {
            MicrophoneStatus(isAllowed: permitted, isMuted: muted, isLive: !listeners.isEmpty)
        }
    }
    public var isPermitted: Bool { lock.withLock { permitted } }
    public var grantCount: Int { lock.withLock { grants } }
    public var isRunning: Bool { lock.withLock { !listeners.isEmpty } }
    public func isRunning(for sessionID: Data) -> Bool {
        lock.withLock { listeners[sessionID] != nil }
    }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    /// `body(true)` runs shortly before opening or closing the device disturbs this Mac's
    /// speakers, and `body(false)` once macOS has settled. macOS stops and starts the speaker
    /// hardware each time, sometimes twice in quick succession, which sounds like static.
    public func observeDeviceChange(_ body: @escaping @Sendable (Bool) -> Void) {
        lock.withLock { onDeviceChange = body }
    }

    public func setPermitted(_ isPermitted: Bool) {
        lock.withLock {
            if isPermitted, !permitted { grants += 1 }
            permitted = isPermitted
        }
        if isPermitted { notify() } else { stop() }
    }

    public func setMuted(_ isMuted: Bool) {
        lock.withLock {
            muted = isMuted
            packetizer.isMuted = isMuted
        }
        notify()
    }

    public func start(
        for sessionID: Data, deliver: @escaping @Sendable (MicrophonePacket) -> Void
    ) throws -> UInt64 {
        let (first, isNew) = try lock.withLock { () -> (UInt64, Bool) in
            guard permitted else { throw MicrophoneCaptureError.notAuthorized }
            if let listener = listeners[sessionID] { return (listener.first, false) }
            let first = listeners.isEmpty ? packetizer.restart() : packetizer.joiningTimestamp
            listeners[sessionID] = Listener(first: first, deliver: deliver)
            return (first, true)
        }
        guard isNew else { return first }
        do {
            // Waits here if another session is opening the device.
            try queue.sync {
                guard !isOpen else { return }
                let opening = beginOpening()
                defer { endOpening(opening) }
                try capture.start { [weak self] in self?.receive($0, lost: $1) }
                isOpen = true
            }
        } catch {
            lock.withLock { listeners[sessionID] = nil }
            throw error
        }
        // Permission may have been withdrawn while the device was opening.
        guard isRunning(for: sessionID) else {
            closeIfUnused()
            throw MicrophoneCaptureError.notAuthorized
        }
        notify()
        return first
    }

    public func stop(for sessionID: Data) {
        guard lock.withLock({ listeners.removeValue(forKey: sessionID) }) != nil else { return }
        closeIfUnused()
        notify()
    }

    public func stop() {
        lock.withLock { listeners = [:] }
        closeIfUnused()
        notify()
    }

    private func closeIfUnused() {
        // A new session may begin before this runs. Then the device stays open.
        queue.async { [self] in if !isRunning { close() } }
    }

    private func close() {
        guard isOpen else { return }
        isOpen = false
        let onDeviceChange = lock.withLock { self.onDeviceChange }
        onDeviceChange(true)
        Thread.sleep(forTimeInterval: Self.fadeSeconds)
        capture.stop()
        settle()
    }

    private func beginOpening() -> DispatchWorkItem {
        let onDeviceChange = lock.withLock { self.onDeviceChange }
        let fade = DispatchWorkItem { onDeviceChange(true) }
        DispatchQueue.global(qos: .userInitiated)
            .asyncAfter(deadline: .now() + Self.openingLeadSeconds, execute: fade)
        return fade
    }

    private func endOpening(_ fade: DispatchWorkItem) {
        fade.cancel()
        settle()
    }

    private func settle() {
        let onDeviceChange = lock.withLock { self.onDeviceChange }
        deviceChanges += 1
        let change = deviceChanges
        queue.asyncAfter(deadline: .now() + Self.settleSeconds) { [self] in
            if deviceChanges == change { onDeviceChange(false) }
        }
    }

    private func receive(_ samples: UnsafeBufferPointer<Float>, lost: Int) {
        // Delivered under the lock, so that nothing follows a stop, mute, or withdrawal.
        lock.withLock {
            guard permitted, !listeners.isEmpty else { return }
            packetizer.skip(frames: lost)
            packetizer.append(samples) { packet in
                for listener in listeners.values where packet.timestamp >= listener.first {
                    listener.deliver(packet)
                }
            }
        }
    }

    private func notify() { lock.withLock { onChange }() }
}
#endif
