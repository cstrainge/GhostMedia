import GhostMediaAppleCore
import Observation
import Testing

@testable import GhostMediaAppleUI

/// The menu bar icon and menu are drawn from the snapshot alone.
@MainActor @Test func soundStatisticsDoNotRedrawTheMenu() {
    func streaming(_ packets: UInt64, isPaused: Bool = false) -> OutputServerSnapshot {
        OutputServerSnapshot(
            state: .streaming(clientLabel: "PC"), isPaused: isPaused,
            health: OutputServerHealth(
                receivedPackets: packets, concealedPackets: 0, outputUnderflows: 0, bufferedMilliseconds: 120))
    }
    final class Count: @unchecked Sendable { var redraws = 0 }
    let count = Count(), model = OutputServerModel(service: nil)
    func draw() {
        withObservationTracking { _ = model.snapshot } onChange: { count.redraws += 1 }
    }
    model.show(streaming(1))
    draw()
    for packets in 2..<10 { model.show(streaming(UInt64(packets))) }
    #expect(count.redraws == 0 && model.health?.receivedPackets == 9)
    model.show(streaming(10, isPaused: true))
    #expect(count.redraws == 1 && model.snapshot.isPaused)
}
