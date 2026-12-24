import AVFoundation
import CoreAudio
import Foundation
import GhostMediaProtocolBridge

/// The devices of this Mac, as `device.list` shows them. All of them are
/// always there, so that a route can be made before anyone needs the device.
///
/// Their IDs are random and stay the same for good, because routes name them. They are no
/// secret, so they are not in the Keychain. Safe to use from any thread.
final class OwnDevices: @unchecked Sendable {
    /// What macOS says about one of them now.
    typealias Look = @Sendable (DeviceKind) -> MemberDevice.State

    private static let all: [(kind: DeviceKind, part: MemberDevice.Part, name: String, label: String)] = [
        (.sound, .uses, "speakers", "Speakers"),
        (.microphone, .provides, "microphone", "Microphone"),
        (.camera, .provides, "camera", "Camera"),
        // A driver will take over its ID, so that routes stay. No other app can use it until then.
        (.sound, .provides, "virtual-speakers", "Virtual speakers (stand-in)"),
    ]

    private let ids: [String: UInt64]
    private let look: Look
    /// The first look for cameras in a process can take 0.6 s, and never ends while all of Swift's
    /// shared worker threads wait for it. A session must not wait for that, so this queue does.
    private let queue = DispatchQueue(label: "GhostMedia.OwnDevices", qos: .utility)
    private let lock = NSLock()
    // Guarded by lock.
    private var camera = MemberDevice.State.missing
    private var isLooking = false

    init(defaults: UserDefaults = .standard, look: @escaping Look = OwnDevices.system) {
        self.look = look
        var ids: [String: UInt64] = [:]
        for device in Self.all {
            let key = "device.\(device.name)"
            let known = defaults.string(forKey: key).flatMap { UInt64($0) } ?? 0
            if known != 0, !ids.values.contains(known) {
                ids[device.name] = known
            } else {
                let new = UInt64.random(in: 1 ... .max)
                defaults.set(String(new), forKey: key)
                ids[device.name] = new
            }
        }
        self.ids = ids
        lookForCamera()
    }

    /// Never waits for the camera: it shows what the last look found, and starts the next one.
    func list() -> [MemberDevice] {
        lookForCamera()
        return Self.all.map {
            let state: MemberDevice.State
            switch ($0.kind, $0.part) {
            case (.camera, _): state = lock.withLock { camera }
            case (.sound, .provides): state = .ready
            default: state = look($0.kind)
            }
            return MemberDevice(id: ids[$0.name]!, kind: $0.kind, part: $0.part, state: state, label: $0.label)
        }
    }

    private func lookForCamera() {
        guard lock.withLock({ defer { isLooking = true }; return !isLooking }) else { return }
        queue.async { [self] in
            let found = look(.camera)
            lock.withLock { (camera, isLooking) = (found, false) }
        }
    }

    /// Never asks the user for anything.
    static let system: Look = { kind in
        switch kind {
        case .sound: return hasDevice(kAudioHardwarePropertyDefaultOutputDevice) ? .ready : .missing
        case .microphone:
            guard hasDevice(kAudioHardwarePropertyDefaultInputDevice) else { return .missing }
            return AVCaptureDevice.authorizationStatus(for: .audio) == .authorized ? .ready : .notPermitted
        case .camera:
            guard AVCaptureDevice.default(for: .video) != nil else { return .missing }
            return AVCaptureDevice.authorizationStatus(for: .video) == .authorized ? .ready : .notPermitted
        default: return .missing
        }
    }

    private static func hasDevice(_ selector: AudioObjectPropertySelector) -> Bool {
        var address = AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var device = AudioDeviceID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        let status = AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &device)
        return status == noErr && device != kAudioObjectUnknown
    }
}
