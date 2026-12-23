import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaInput

private let there = InputArrival(edge: .right, monitor: 9, position: 500)

private final class Rig {
    private final class Outbox { var messages: [InputMessage] = [] }
    private let outbox = Outbox()
    var source: InputSource
    var now = 10.0
    init(isClient: Bool = false) {
        source = InputSource(isClient: isClient) { [outbox] in outbox.messages.append($0) }
    }
    func sent() -> [InputMessage] {
        defer { outbox.messages = [] }
        return outbox.messages
    }
    var atEdge: InputSource.Pointer { .init(exit: (.left, there)) }
    func move(_ x: Int32, _ pointer: InputSource.Pointer? = nil, after: Double = 0.01) {
        now += after
        source.moved(x: x, y: 0, pointer: pointer ?? atEdge, at: now)
    }
    func push() { for _ in 0..<5 { move(-10) } }
    func receive(_ event: InputEvent, control: UInt32 = 2) throws {
        try source.receive(InputMessage(control: control, event: event), at: now)
    }
    func key(_ key: InputSource.Key, isDown: Bool) -> Bool { source.key(key, isDown: isDown) }
    func button(_ button: InputButton, isDown: Bool) -> Bool {
        source.button(button, isDown: isDown, at: now)
    }
    func wheel(vertical: Int32, horizontal: Int32) -> Bool {
        source.wheel(vertical: vertical, horizontal: horizontal)
    }
    func news() -> [InputSource.News] { source.takeNews() }
    func take() throws {
        push()
        try receive(.accept)
        _ = sent()
        _ = source.takeNews()
    }
}

@Test func aPushThroughTheEdgeAsksOnce() throws {
    let rig = Rig()
    rig.move(-500)  // This one brought the pointer to the edge.
    #expect(rig.sent().isEmpty)
    for _ in 0..<4 { rig.move(-10) }
    #expect(rig.sent() == [.init(control: 2, event: .enter(.right, monitor: 9, position: 500))])
    rig.push()
    #expect(rig.sent().isEmpty && !rig.source.isControlling)
    try rig.receive(.accept)
    #expect(rig.source.isControlling && rig.news() == [.began])
    rig.move(-3)
    rig.move(5)
    #expect(rig.sent().map(\.event) == [.move(.init(x: -3)), .move(.init(x: 2))])
}

@Test func slowInwardOrForbiddenMovementNeverAsks() {
    for (step, pointer, after): (Int32, InputSource.Pointer?, Double) in [
        (-10, nil, 0.1), (10, nil, 0.01), (-10, .init(isClear: true), 0.01),
        (-10, .init(exit: (.left, there), mayCross: false), 0.01),
    ] {
        let rig = Rig()
        for _ in 0..<30 { rig.move(step, pointer, after: after) }
        #expect(rig.sent().isEmpty)
    }
    let rig = Rig()
    #expect(!rig.button(.left, isDown: true))
    rig.push()
    #expect(rig.sent().isEmpty)  // A drag stays here.
    #expect(!rig.button(.left, isDown: false))
    rig.push()
    #expect(rig.sent().count == 1)
}

@Test func withoutAnAnswerTheMouseStaysAndALateOneIsGivenBack() throws {
    let rig = Rig()
    rig.push()
    _ = rig.sent()
    rig.now += 0.31
    rig.source.tick(at: rig.now)
    #expect(rig.news() == [.noAnswer])
    try rig.receive(.accept)
    #expect(!rig.source.isControlling)
    #expect(rig.sent() == [.init(control: 2, event: .leave(.tooLate))])
    #expect(throws: InputStreamError.self) { try rig.receive(.accept) }
}

@Test func comingHomeNeedsClearanceAndANewPush() throws {
    let rig = Rig()
    try rig.take()
    try rig.receive(.leave(.edge(.right, monitor: 9, position: 7)))
    #expect(rig.news() == [.ended(.edge(.init(edge: .right, monitor: 9, position: 7)))])
    rig.push()
    #expect(rig.sent().isEmpty)
    rig.move(20, .init(isClear: true))
    rig.push()
    #expect(rig.sent() == [.init(control: 4, event: .enter(.right, monitor: 9, position: 500))])
}

@Test func buttonsAndKeysNeverReachBothComputers() throws {
    let rig = Rig()
    let a = InputSource.Key(page: 7, usage: 4), fn = InputSource.Key(page: 0, usage: 63)
    #expect(!rig.key(a, isDown: true))  // Typed here.
    try rig.take()
    #expect(!rig.key(a, isDown: false))  // So its release is seen here.
    #expect(rig.sent().isEmpty)
    #expect(rig.key(a, isDown: true) && rig.key(a, isDown: true))
    #expect(rig.key(fn, isDown: true) && rig.button(.right, isDown: true))
    #expect(rig.sent().map(\.event) == [
        .key(usagePage: 7, usage: 4, isDown: true), .button(.right, isDown: true, .init()),
    ])
    rig.source.release(.stopped, at: rig.now)
    #expect(rig.sent().map(\.event) == [.leave(.ending)])
    // Local apps never saw them go down.
    #expect(rig.key(a, isDown: false) && rig.button(.right, isDown: false))
    #expect(rig.sent().isEmpty)
    #expect(!rig.key(a, isDown: true))
    #expect(!rig.wheel(vertical: 120, horizontal: 0))
}

@Test func silenceGivesTheMouseBack() throws {
    let rig = Rig()
    try rig.take()
    for _ in 0..<8 {
        rig.now += 0.25
        rig.source.tick(at: rig.now)
        guard case .alive(let time) = try #require(rig.sent().first).event else { return #expect(Bool(false)) }
        try rig.receive(.aliveReply(microseconds: time))
    }
    rig.now += 1
    // Arriving too late, this must not revive it.
    try rig.receive(.alive(microseconds: 1))
    #expect(!rig.source.isControlling && rig.news() == [.ended(.silence)])
}

@Test func aBigScrollIsSplit() throws {
    let rig = Rig()
    try rig.take()
    #expect(rig.wheel(vertical: -25_000, horizontal: 120))
    #expect(rig.sent().map(\.event) == [
        .wheel(vertical: -12_000, horizontal: 120, .init()),
        .wheel(vertical: -12_000, horizontal: 0, .init()),
        .wheel(vertical: -1_000, horizontal: 0, .init()),
    ])
}

@Test func whatOnlyASourceMaySendIsRefused() throws {
    #expect(throws: InputStreamError.self) { try Rig().receive(.accept) }
    let rig = Rig()
    try rig.take()
    #expect(throws: InputStreamError.self) { try rig.receive(.move(.init(x: 1))) }
    #expect(throws: InputStreamError.self) { try rig.receive(.accept, control: 4) }
}

@Test func everyMacKeyGoesOutAsTheKeyItComesInAs() {
    for (usage, code) in MacKey.codes {
        guard let back = MacKey.usage(ofKeyCode: code) else {
            Issue.record("no usage for key code \(code)")
            continue
        }
        #expect(MacKey(usagePage: 7, usage: back) == MacKey(usagePage: 7, usage: usage))
    }
    #expect(MacKey.usage(ofKeyCode: 0x2A) == 0x31)  // Backslash, not the ISO key.
    #expect(MacKey.usage(ofKeyCode: 0x37) == 0xE3)  // Left Command is the Windows key.
    #expect(MacKey.usage(ofKeyCode: 0x39) == 0x39)
    #expect(MacKey.usage(ofKeyCode: 0x3F) == nil)  // Fn stays here.
}
