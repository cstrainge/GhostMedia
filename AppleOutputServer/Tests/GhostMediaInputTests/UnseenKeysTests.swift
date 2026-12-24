import Testing

@testable import GhostMediaInput

private typealias Look = (isCounted: Bool, seesKeys: Bool, time: Double)

private func presses(_ looks: [Look]) -> [Bool] {
    var keys = UnseenKeys()
    return looks.map { keys.isPress(isCounted: $0.isCounted, seesKeys: $0.seesKeys, at: $0.time) }
}

@Test func aKeyThatTheTapShowsALittleLaterIsNotTheMacsOwn() {
    let looks: [Look] = [(false, false, 0), (true, false, 1), (true, true, 1.01), (false, false, 9)]
    #expect(presses(looks) == [false, false, false, false])
}

@Test func aKeyThatTheTapNeverShowsEndsControl() {
    // More of them do not put it off.
    let looks: [Look] = [(true, false, 1), (true, false, 1.2), (false, false, 1.25), (false, false, 1.3)]
    #expect(presses(looks) == [false, false, true, false])
}
