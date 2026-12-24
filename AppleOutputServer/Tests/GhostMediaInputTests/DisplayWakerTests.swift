import Foundation
import IOKit.pwr_mgt
import Testing

@testable import GhostMediaInput

/// What macOS holds for this process under our name.
private func reports() -> Int {
    var all: Unmanaged<CFDictionary>?
    guard IOPMCopyAssertionsByProcess(&all) == kIOReturnSuccess,
          let byProcess = all?.takeRetainedValue() as? [NSNumber: [[String: Any]]]
    else { return -1 }
    return (byProcess[NSNumber(value: getpid())] ?? [])
        .count { $0[kIOPMAssertionNameKey] as? String == DisplayWaker.name }
}

@Test func activityIsNoLongerReportedOnceControlEnds() {
    let waker = DisplayWaker()
    #expect(reports() == 0)
    waker.begin()
    waker.begin()  // Without an end between, for example after a crash of the connection.
    #expect(reports() == 1)
    waker.end()
    #expect(reports() == 0)
    waker.end()
}
