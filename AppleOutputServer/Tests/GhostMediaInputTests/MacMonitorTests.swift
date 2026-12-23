import CoreGraphics
import Testing

@testable import GhostMediaInput

@Test func monitorNumbersAreStableUniqueAndNeverZero() {
    let ids = MacMonitor.ids(for: ["b", "a", "c"])
    #expect(Set(ids).count == 3 && !ids.contains(0))
    #expect(MacMonitor.ids(for: ["a", "b"]) == [ids[1], ids[0]])
    // The same name twice is the surest clash.
    let clash = MacMonitor.ids(for: ["a", "a"])
    #expect(clash[0] == ids[1] && clash[1] != ids[1] && clash[1] != 0)
}

@Test func pixelsTurnWithTheScreen() {
    let panel = CGSize(width: 3840, height: 2160)
    #expect(MacMonitor.turned(panel, like: CGSize(width: 1920, height: 1080)) == panel)
    #expect(
        MacMonitor.turned(panel, like: CGSize(width: 1080, height: 1920))
            == CGSize(width: 2160, height: 3840))
}

@Test func thisMacsMonitorsMakeSense() {
    for monitor in MacMonitor.current() {
        #expect(monitor.id != 0)
        #expect(monitor.pixels.width >= 1 && monitor.pixels.height >= 1)
    }
}
