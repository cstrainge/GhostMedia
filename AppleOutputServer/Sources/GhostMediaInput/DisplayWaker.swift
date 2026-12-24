import Foundation
import IOKit.pwr_mgt

/// Wakes the display when a client takes control. It reports activity only that once and
/// takes the report back when control ends, so that it never holds off the screen lock:
/// macOS can keep such a report for as long as its display sleep setting, even forever.
/// Use it from one thread at a time.
final class DisplayWaker {
    static let name = "GhostMedia is being controlled"
    private var activity = IOPMAssertionID(kIOPMNullAssertionID)

    func begin() {
        end()
        IOPMAssertionDeclareUserActivity(Self.name as CFString, kIOPMUserActiveLocal, &activity)
    }

    func end() {
        guard activity != IOPMAssertionID(kIOPMNullAssertionID) else { return }
        IOPMAssertionRelease(activity)
        activity = IOPMAssertionID(kIOPMNullAssertionID)
    }

    deinit { end() }
}
