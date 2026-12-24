import Foundation

/// What a session can use on this Mac, one session at a time. The speakers are not here:
/// they play every session at once.
enum LeasedDevice: CaseIterable { case microphone, camera, input, clipboard }

/// Keeps one session from taking over, or stopping, what another one is using. Safe to call
/// from any thread.
final class DeviceLeases: @unchecked Sendable {
    private let lock = NSLock()
    private var holders: [LeasedDevice: [UInt8]] = [:]  // Session IDs. Guarded by lock.

    /// True if the session has the device now, also if it had it before.
    func take(_ device: LeasedDevice, for sessionID: [UInt8]) -> Bool {
        lock.withLock {
            if holders[device] == nil { holders[device] = sessionID }
            return holders[device] == sessionID
        }
    }

    func holds(_ device: LeasedDevice, _ sessionID: [UInt8]) -> Bool {
        lock.withLock { holders[device] == sessionID }
    }

    /// Does nothing if another session has it.
    func release(_ device: LeasedDevice, by sessionID: [UInt8]) {
        lock.withLock { if holders[device] == sessionID { holders[device] = nil } }
    }
}
