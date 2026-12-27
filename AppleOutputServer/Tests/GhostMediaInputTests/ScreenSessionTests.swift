import CoreGraphics
import Testing

@testable import GhostMediaInput

@Test func aLockedScreenIsStillThisUsers() {
    let onScreen = kCGSessionOnConsoleKey as String
    let locked = ScreenSession([onScreen: true, "CGSSessionScreenIsLocked": true])
    #expect(!locked.isSwitchedOut && locked.isLocked)
    let open = ScreenSession([onScreen: true])
    #expect(!open.isSwitchedOut && !open.isLocked)
    #expect(ScreenSession([onScreen: false]).isSwitchedOut)
    #expect(ScreenSession([:]).isSwitchedOut)
    let unknown = ScreenSession(nil)
    #expect(unknown.isSwitchedOut && unknown.isLocked)
}
