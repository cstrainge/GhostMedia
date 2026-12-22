import Foundation
import IOKit
import IOKit.hidsystem

/// The Caps Lock state of this Mac. An injected key press does not change it.
final class CapsLock: @unchecked Sendable {
    private let connection: io_connect_t

    init() {
        var connection = io_connect_t(0)
        let service = IOServiceGetMatchingService(
            kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass))
        if service != 0 {
            IOServiceOpen(service, mach_task_self_, UInt32(kIOHIDParamConnectType), &connection)
            IOObjectRelease(service)
        }
        self.connection = connection
    }

    deinit { if connection != 0 { IOServiceClose(connection) } }

    var isOn: Bool {
        var isOn = false
        IOHIDGetModifierLockState(connection, Int32(kIOHIDCapsLockState), &isOn)
        return isOn
    }

    func toggle() { IOHIDSetModifierLockState(connection, Int32(kIOHIDCapsLockState), !isOn) }
}
