import CoreGraphics
import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaInput

private final class Recorder: InputInjector {
    enum Action: Equatable {
        case move(CGPoint, Int32, Int32, InputButton?)
        case button(InputButton, Bool, Int)
        case scroll(Int32, Int32)
        case key(MacKey, Bool, Bool)
    }
    var actions: [Action] = []
    var position = CGPoint.zero
    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {
        self.position = position
        actions.append(.move(position, countsX, countsY, held))
    }
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int) {
        actions.append(.button(button, isDown, clickCount))
    }
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {
        actions.append(.scroll(vertical, horizontal))
    }
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) {
        actions.append(.key(key, isDown, isRepeat))
    }
    var keys: [Action] {
        actions.filter { if case .key = $0 { true } else { false } }
    }
    var releases: [Action] {
        actions.filter { if case .button(_, false, _) = $0 { true } else { false } }
    }
}

private final class Desk: InputTargetEnvironment {
    var isControlAllowed = true
    var isSwitchedOut = false
    var layout = ScreenLayout(screens: [CGRect(x: 0, y: 0, width: 1000, height: 800)])
    var homeEdge = InputEdge.left
    var givenExits: [DeskEdgePart]?
    var exits: [DeskEdgePart] { givenExits ?? layout.map { [$0.wholeEdge(homeEdge)] } ?? [] }
    var isPointerHeld = false
    var isPointerHidden = false
    /// What a new look would find, when the last answer is out of date.
    var isHeldByNow: Bool?
    func checkPointerHeld() -> Bool {
        isPointerHeld = isHeldByNow ?? isPointerHeld
        return isPointerHeld
    }
    var doubleClickInterval = 0.5
    var keyRepeat = (delay: 0.5, interval: 0.05)
    var pointerPosition: CGPoint?
    var local = LocalInput()
    var changes: [Bool] = []
    func takeLocalInput() -> LocalInput {
        defer { local = LocalInput() }
        return local
    }
    let monitors: [DeskMonitor] = []
    func controlChanged(isControlled: Bool) { changes.append(isControlled) }
}

/// A target with a clock and a source that adds up its totals.
private final class Rig {
    let recorder = Recorder()
    let desk = Desk()
    let target: InputTarget
    var now = 100.0
    var totals = InputTotals()
    var number: UInt32 = 1

    init() {
        target = InputTarget(
            injector: recorder, environment: desk, peerIsClient: true,
            isControlAllowed: { [desk] in desk.isControlAllowed })
    }
    func send(_ event: InputEvent, control: UInt32? = nil) throws -> [InputEvent] {
        try target.receive(InputMessage(control: control ?? number, event: event), at: now)
            .map(\.event)
    }
    @discardableResult
    func enter(position: UInt16 = 32768) throws -> [InputEvent] {
        totals = InputTotals()
        target.exits = desk.exits
        return try send(.enter(desk.homeEdge, monitor: 1, position: position))
    }
    /// Without `alive` messages, which the timing tests check.
    @discardableResult
    func move(_ x: Int32, _ y: Int32 = 0, after: Double = 0.01) throws -> [InputEvent] {
        now += after
        totals.x &+= x
        totals.y &+= y
        return try send(.move(totals)).filter { if case .alive = $0 { false } else { true } }
    }
    @discardableResult
    func press(_ button: InputButton, _ isDown: Bool) throws -> [InputEvent] {
        now += 0.01
        return try send(.button(button, isDown: isDown, totals))
    }
    @discardableResult
    func key(_ usage: UInt32, _ isDown: Bool, page: UInt32 = 7) throws -> [InputEvent] {
        now += 0.01
        return try send(.key(usagePage: page, usage: usage, isDown: isDown))
    }
    /// Leaves the pointer pinned at the left edge with no push counted.
    func reachEdge() throws {
        try move(200, after: 0.6)
        for _ in 0..<20 where recorder.position.x > 0 { try move(-100) }
        #expect(recorder.position.x == 0)
        now += 0.2
    }
}

@Test func arrivesWellInsideTheScreen() throws {
    let rig = Rig()
    #expect(try rig.enter() == [.accept])
    #expect(rig.recorder.position.x == 80)
    #expect(abs(rig.recorder.position.y - 399.5) < 0.1)
    #expect(rig.target.isControlled)
}

@Test func refusesWithTheReason() throws {
    let rig = Rig()
    rig.desk.isControlAllowed = false
    #expect(try rig.enter() == [.refuse(.permission)])
    rig.desk.isControlAllowed = true
    rig.desk.isSwitchedOut = true
    rig.number = 3
    #expect(try rig.enter() == [.refuse(.locked)])
    rig.desk.isSwitchedOut = false
    rig.desk.layout = nil
    rig.number = 5
    #expect(try rig.enter() == [.refuse(.unavailable)])
    #expect(rig.recorder.actions.isEmpty)
    #expect(try rig.move(10).isEmpty)
    #expect(rig.recorder.actions.isEmpty)
}

@Test func controlNumbersMustRiseAndBelongToThePeer() throws {
    let rig = Rig()
    rig.number = 5
    try rig.enter()
    for bad: UInt32 in [5, 3, 6] {
        #expect(throws: InputTargetError.invalidControlNumber) {
            try rig.send(.enter(.left, monitor: 1, position: 0), control: bad)
        }
    }
    #expect(throws: InputTargetError.unexpectedMessage) { try rig.send(.accept) }
}

@Test func countsArriveUnchangedAndWrap() throws {
    let rig = Rig()
    try rig.enter()
    try rig.move(.max)
    rig.recorder.actions = []
    try rig.move(7, -3)
    guard case .move(_, 7, -3, nil) = rig.recorder.actions.last else {
        Issue.record("wrong counts: \(rig.recorder.actions)")
        return
    }
}

@Test func oldControlIsIgnored() throws {
    let rig = Rig()
    try rig.enter()
    rig.number = 3
    try rig.enter()
    let before = rig.recorder.actions
    #expect(try rig.send(.move(InputTotals(x: 50)), control: 1).isEmpty)
    #expect(try rig.send(.leave(.shortcut), control: 1).isEmpty)
    #expect(rig.recorder.actions == before)
    #expect(rig.target.isControlled)
}

@Test func aDeliberatePushGoesHome() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    #expect(try rig.move(-20).isEmpty)
    guard case .leave(.edge(_, _, let position)) = try rig.move(-20).last else {
        Issue.record("did not go home")
        return
    }
    #expect(abs(Int(position) - 32768) < 100)
    #expect(!rig.target.isControlled)
}

@Test func aSlowOrBrokenPushDoesNot() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    for _ in 0..<20 { #expect(try rig.move(-20, after: 0.16).isEmpty) }
    #expect(try rig.move(-30, after: 0.2).isEmpty)
    try rig.move(5)
    try rig.move(-10)
    #expect(try rig.move(-30).isEmpty)
    #expect(rig.target.isControlled)
}

@Test func aFastFlickStopsAtTheEdge() throws {
    let rig = Rig()
    try rig.enter()
    try rig.move(300, after: 0.6)
    #expect(try rig.move(-3000).isEmpty)
    #expect(rig.recorder.position.x == 0)
    #expect(rig.target.isControlled)
}

@Test func cannotBounceStraightBackButIsNotStuck() throws {
    let rig = Rig()
    try rig.enter()
    // Arrives and is pushed straight back, for less than half a second.
    for _ in 0..<40 { #expect(try rig.move(-50).isEmpty) }
    #expect(rig.recorder.position.x == 0)
    // The same person keeps pushing, and gets home soon after.
    var replies: [InputEvent] = []
    for _ in 0..<15 where replies.isEmpty { replies = try rig.move(-50) }
    #expect(!rig.target.isControlled)
}

@Test func aHeldButtonOrPointerNeverGoesHome() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    try rig.press(.left, true)
    for _ in 0..<10 { #expect(try rig.move(-50).isEmpty) }
    guard case .move(_, -50, 0, .left) = rig.recorder.actions.last else {
        Issue.record("not a drag")
        return
    }
    try rig.press(.left, false)
    rig.desk.isPointerHeld = true
    let position = rig.recorder.position
    for _ in 0..<10 { #expect(try rig.move(-50).isEmpty) }
    // The counts still arrive, though the pointer stays.
    #expect(rig.recorder.actions.last == .move(position, -50, 0, nil))
    #expect(rig.target.isControlled)
}

@Test func aPointerTakenSinceTheLastLookNeverGoesHome() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    rig.desk.isHeldByNow = true
    for _ in 0..<10 { #expect(try rig.move(-50).isEmpty) }
    #expect(rig.target.isControlled)
    #expect(rig.target.wasPointerHeld)
    // The way home works again once the app lets go.
    rig.desk.isHeldByNow = false
    rig.desk.isPointerHeld = false
    for _ in 0..<10 where rig.target.isControlled { try rig.move(-50) }
    #expect(!rig.target.isControlled)
}

@Test func aHeldPointerStaysWhereTheAppPutIt() throws {
    let rig = Rig()
    try rig.enter()
    try rig.move(300)
    // The game centres and hides it.
    rig.desk.isPointerHeld = true
    rig.desk.pointerPosition = CGPoint(x: 500, y: 400)
    for _ in 0..<50 { try rig.move(40, 7) }
    #expect(rig.recorder.actions.last == .move(CGPoint(x: 500, y: 400), 40, 7, nil))
    try rig.press(.left, true)
    #expect(rig.recorder.position == CGPoint(x: 500, y: 400))
    // It goes on from there when the game lets go.
    rig.desk.isPointerHeld = false
    try rig.move(10)
    #expect(abs(rig.recorder.position.x - 500) < 30 && rig.recorder.position.x > 500)
}

@Test func anAppMovingTheFreePointerIsNoticedAfterAPause() throws {
    let rig = Rig()
    try rig.enter()
    try rig.move(10)
    rig.desk.pointerPosition = CGPoint(x: 700, y: 600)
    try rig.move(1)
    #expect(rig.recorder.position.x < 100)
    try rig.move(1, after: 0.1)
    #expect(abs(rig.recorder.position.x - 700) < 5)
}

@Test func localUseIsNoticedWithoutAMessage() throws {
    let rig = Rig()
    try rig.enter()
    rig.desk.local = LocalInput(movement: 30)
    #expect(rig.target.tick(at: rig.now + 0.02).isEmpty)
    rig.desk.local = LocalInput(movement: 30)
    #expect(rig.target.tick(at: rig.now + 0.04).map(\.event) == [.leave(.localInput)])
    rig.number = 3
    try rig.enter()
    rig.desk.local = LocalInput(isPressed: true)
    #expect(rig.target.tick(at: rig.now + 0.02).map(\.event) == [.leave(.localInput)])
    #expect(rig.desk.changes == [true, false, true, false])
}

@Test func roundTripsAreMeasured() throws {
    let rig = Rig()
    try rig.enter()
    rig.now += 0.03
    _ = try rig.send(.aliveReply(microseconds: 100_010_000))
    #expect(rig.target.roundTrips.count == 1)
    #expect(abs(rig.target.roundTrips.longest - 0.02) < 0.001)
}

@Test func anAppPlacingThePointerIsNotAPush() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    #expect(try rig.move(-30).isEmpty)
    rig.target.pointerWasPlaced(at: CGPoint(x: 0, y: 400))
    #expect(try rig.move(-30).isEmpty)
    #expect(rig.target.isControlled)
}

@Test func aClickLandsAfterItsMovement() throws {
    let rig = Rig()
    try rig.enter()
    rig.recorder.actions = []
    rig.now += 0.01
    _ = try rig.send(.button(.right, isDown: true, InputTotals(x: 30)))
    #expect(rig.recorder.actions.count == 2)
    guard case .move(_, 30, 0, nil) = rig.recorder.actions[0] else {
        Issue.record("no movement first")
        return
    }
    #expect(rig.recorder.actions[1] == .button(.right, true, 1))
}

@Test func countsClicks() throws {
    let rig = Rig()
    try rig.enter()
    rig.recorder.actions = []
    for _ in 0..<2 {
        try rig.press(.left, true)
        try rig.press(.left, false)
    }
    try rig.press(.right, true)
    try rig.press(.right, false)
    rig.now += 0.4
    try rig.move(100)
    try rig.press(.left, true)
    let counts = rig.recorder.actions.compactMap {
        if case .button(_, _, let count) = $0 { count } else { nil }
    }
    #expect(counts == [1, 1, 2, 2, 1, 1, 1])
}

@Test func repeatedButtonStatesAreIgnored() throws {
    let rig = Rig()
    try rig.enter()
    rig.recorder.actions = []
    try rig.press(.left, false)
    try rig.press(.left, true)
    try rig.press(.left, true)
    #expect(rig.recorder.actions == [.button(.left, true, 1)])
}

/// Section 7: each way control can end, with two buttons held.
@Test(arguments: [
    "leave", "silence", "permission", "switch", "screens", "key", "mouse", "connection", "enter",
])
func releasesEverythingWhenControlEnds(cause: String) throws {
    let rig = Rig()
    try rig.enter()
    try rig.press(.left, true)
    try rig.press(.back, true)
    #expect(rig.recorder.releases.isEmpty)
    var sent: [InputEvent] = []
    var expected: [InputEvent] = []
    var isStillControlled = false
    switch cause {
    case "leave": sent = try rig.send(.leave(.shortcut))
    case "silence":
        sent = rig.target.tick(at: rig.now + 1).map(\.event)
    case "permission":
        rig.desk.isControlAllowed = false
        sent = try rig.move(10)
        expected = [.leave(.permission)]
        guard case .button = rig.recorder.actions.last else {
            Issue.record("moved without permission")
            return
        }
    case "switch":
        rig.desk.isSwitchedOut = true
        sent = rig.target.tick(at: rig.now).map(\.event)
        expected = [.leave(.locked)]
    case "screens":
        rig.desk.layout = nil
        sent = rig.target.tick(at: rig.now).map(\.event)
        expected = [.leave(.ending)]
    case "key":
        sent = rig.target.localKeyOrButtonPressed().map(\.event)
        expected = [.leave(.localInput)]
    case "mouse":
        #expect(rig.target.localMouseMoved(x: 20, y: 0, at: rig.now).isEmpty)
        sent = rig.target.localMouseMoved(x: 0, y: 20, at: rig.now + 0.1).map(\.event)
        expected = [.leave(.localInput)]
    case "connection": rig.target.stop()
    default:
        rig.number = 3
        sent = try rig.enter()
        expected = [.accept]
        isStillControlled = true
    }
    #expect(sent == expected)
    #expect(rig.recorder.releases == [.button(.back, false, 1), .button(.left, false, 1)])
    #expect(rig.target.isControlled == isStillControlled)
    let after = rig.recorder.actions.count
    rig.target.stop()
    #expect(rig.recorder.actions.count == after)
}

@Test func aBumpedDeskKeepsControl() throws {
    let rig = Rig()
    try rig.enter()
    for step in 0..<20 {
        let time = rig.now + Double(step) * 0.6
        #expect(rig.target.localMouseMoved(x: 30, y: 0, at: time).isEmpty)
    }
}

@Test func aLateMessageDoesNotReviveControl() throws {
    let rig = Rig()
    try rig.enter()
    let before = rig.recorder.actions
    #expect(try rig.move(10, after: 1.5).isEmpty)
    #expect(rig.recorder.actions == before)
    #expect(!rig.target.isControlled)
}

@Test func aliveIsSentAndAnswered() throws {
    let rig = Rig()
    #expect(rig.target.tick(at: 1).isEmpty)
    try rig.enter()
    #expect(rig.target.tick(at: rig.now + 0.2).isEmpty)
    #expect(
        rig.target.tick(at: rig.now + 0.25).map(\.event) == [.alive(microseconds: 100_250_000)])
    #expect(rig.target.tick(at: rig.now + 0.3).isEmpty)
    #expect(try rig.send(.alive(microseconds: 42)) == [.aliveReply(microseconds: 42)])
}

@Test func theOutermostScreenLeadsHome() throws {
    let layout = try #require(
        ScreenLayout(screens: [
            CGRect(x: 0, y: 0, width: 1000, height: 800),
            CGRect(x: -500, y: 200, width: 500, height: 400),
        ]))
    let arrival = layout.arrival(on: 2, through: .left, position: 0, inset: 80)
    #expect(arrival == CGPoint(x: -420, y: 200))
    // From the first screen the second is open, except where there is no screen beside it.
    #expect(
        layout.moving(CGPoint(x: 5, y: 300), by: CGVector(dx: -10, dy: 0))
            == CGPoint(x: -5, y: 300))
    #expect(
        layout.moving(CGPoint(x: 5, y: 100), by: CGVector(dx: -10, dy: 0))
            == CGPoint(x: 0, y: 100))
    #expect(layout.distance(from: CGPoint(x: 0, y: 100), to: layout.wholeEdge(.left)) == nil)
    #expect(ScreenLayout(screens: [.zero]) == nil)
}

@Test(arguments: InputEdge.allCases)
func everyEdgeMapsWholeAndBack(edge: InputEdge) throws {
    let layout = try #require(
        ScreenLayout(screens: [CGRect(x: 10, y: 20, width: 1512, height: 982)]))
    for position: UInt16 in [0, 1, 20000, 65535] {
        let point = layout.arrival(on: 1, through: edge, position: position, inset: 80)
        #expect(layout.position(of: point, along: layout.wholeEdge(edge)) == position)
        #expect(try #require(layout.distance(from: point, to: layout.wholeEdge(edge))) == 80)
    }
}

@Test func everyMessageSurvivesTheWire() throws {
    let totals = InputTotals(x: .min, y: .max)
    var events: [InputEvent] = [
        .enter(.bottom, monitor: 7, position: 65535), .accept, .refuse(.unavailable), .move(totals),
        .wheel(vertical: -120, horizontal: 12000, totals),
        .wheel(vertical: 7, horizontal: 0, isFine: true, totals),
        .key(usagePage: 7, usage: 0xE3, isDown: true), .leave(.edge(.top, monitor: 7, position: 9)),
        .leave(.shortcut), .leave(.localInput), .leave(.permission), .leave(.locked),
        .leave(.tooLate), .leave(.ending), .alive(microseconds: .max),
        .aliveReply(microseconds: 1),
    ]
    events += InputButton.allCases.map { .button($0, isDown: true, totals) }
    var sender = InputMessageCodec()
    var receiver = InputMessageCodec()
    for event in events {
        let message = InputMessage(control: 7, event: event)
        #expect(try receiver.decode(try sender.encode(message)) == message)
    }
    #expect(throws: InputStreamError.malformed) {
        try sender.encode(InputMessage(control: 0, event: .accept))
    }
    let skipped = try sender.encode(InputMessage(control: 7, event: .accept))
    let next = try sender.encode(InputMessage(control: 7, event: .accept))
    #expect(throws: InputStreamError.outOfSequence) { try receiver.decode(next) }
    #expect(throws: Never.self) { try receiver.decode(skipped) }
    #expect(throws: InputStreamError.outOfSequence) { try receiver.decode(skipped) }
    #expect(throws: InputStreamError.malformed) { try receiver.decode(Data(count: 31)) }
}

@Test func buildsMacEventsWithoutPostingThem() throws {
    var events: [CGEvent] = []
    let mac = MacInputEvents(isScrollingNatural: { false }) { events.append($0) }
    let point = CGPoint(x: 100, y: 50)
    mac.move(to: point, countsX: -7, countsY: 9, held: nil)
    mac.move(to: point, countsX: 1, countsY: 0, held: .right)
    mac.button(.back, isDown: true, at: point, clickCount: 1)
    mac.button(.left, isDown: false, at: point, clickCount: 2)
    mac.scroll(vertical: 120, horizontal: 120, at: point)
    #expect(
        events.map(\.type) == [
            .mouseMoved, .rightMouseDragged, .otherMouseDown, .leftMouseUp, .scrollWheel,
        ])
    #expect(events.allSatisfy { $0.location == point })
    #expect(
        events.allSatisfy {
            $0.getIntegerValueField(.eventSourceUserData) == MacInputEvents.marker
        })
    #expect(events[0].getIntegerValueField(.mouseEventDeltaX) == -7)
    #expect(events[0].getIntegerValueField(.mouseEventDeltaY) == 9)
    #expect(events[2].getIntegerValueField(.mouseEventButtonNumber) == 3)
    #expect(events[3].getIntegerValueField(.mouseEventClickState) == 2)
    #expect(events[4].getIntegerValueField(.scrollWheelEventPointDeltaAxis1) == 48)
    #expect(events[4].getIntegerValueField(.scrollWheelEventPointDeltaAxis2) == -48)

    // Small steps add up instead of being lost.
    events = []
    for _ in 0..<120 { mac.scroll(vertical: 1, horizontal: 0, at: point) }
    let total = events.reduce(0) {
        $0 + $1.getIntegerValueField(.scrollWheelEventPointDeltaAxis1)
    }
    #expect((47...48).contains(total))
}

private let a = MacKey.ordinary(0), command = MacKey.modifier(.leftCommand)

@Test func keysAreReleasedHoweverControlEnds() throws {
    let endings: [(Rig) throws -> Void] = [
        { _ = try $0.send(.leave(.ending)) },
        { $0.now += 1.1; _ = $0.target.tick(at: $0.now) },
        { $0.desk.isControlAllowed = false; _ = $0.target.tick(at: $0.now) },
        { $0.desk.isSwitchedOut = true; _ = $0.target.tick(at: $0.now) },
        { $0.desk.layout = nil; _ = $0.target.tick(at: $0.now) },
        { $0.desk.local.isPressed = true; _ = $0.target.tick(at: $0.now) },
        { $0.desk.local.movement = 100; _ = $0.target.tick(at: $0.now) },
        { $0.target.stop() },
        { $0.number = 3; try $0.enter() },
    ]
    for end in endings {
        let rig = Rig()
        try rig.enter()
        try rig.key(0xE3, true)
        try rig.key(0x04, true)
        try rig.press(.left, true)
        rig.recorder.actions = []
        try end(rig)
        #expect(rig.recorder.keys == [.key(a, false, false), .key(command, false, false)])
        #expect(rig.recorder.releases.count == 1)
    }
}

@Test func goingHomeWithAKeyHeldReleasesIt() throws {
    let rig = Rig()
    try rig.enter()
    try rig.reachEdge()
    try rig.key(0x1A, true)
    for _ in 0..<10 where rig.target.isControlled { try rig.move(-50) }
    #expect(!rig.target.isControlled)
    #expect(rig.recorder.keys.last == .key(.ordinary(0x0D), false, false))
    // A late release is of an old control, so nothing happens.
    let before = rig.recorder.actions
    try rig.key(0x1A, false)
    #expect(rig.recorder.actions == before)
}

@Test func onlyKeysThatWentDownComeUpAndOnlyOnce() throws {
    let rig = Rig()
    try rig.enter()
    try rig.key(0x04, false)
    try rig.key(0x04, true)
    try rig.key(0x04, true)
    try rig.key(0x04, false)
    try rig.key(0x04, false)
    #expect(rig.recorder.keys == [.key(a, true, false), .key(a, false, false)])
    rig.recorder.actions = []
    try rig.key(0xFFFF, true)  // Unknown keys and pages.
    try rig.key(0x04, true, page: 0x0C)
    try rig.key(0x04, true, page: 1)
    #expect(rig.recorder.keys.isEmpty)
}

@Test func theLastKeyRepeatsAtThisMacsRate() throws {
    let rig = Rig()
    try rig.enter()
    try rig.key(0x05, true)
    try rig.key(0x04, true)
    try rig.key(0xE1, true)
    rig.recorder.actions = []
    // The peer says something every 10 ms. The delay is 0.5 s, then there is one each 0.05 s.
    for _ in 0..<99 {
        rig.now += 0.01
        _ = try rig.send(.move(rig.totals))
    }
    #expect((9...11).contains(rig.recorder.keys.count))
    #expect(rig.recorder.keys.allSatisfy { $0 == .key(a, true, true) })
    try rig.key(0x04, false)
    rig.recorder.actions = []
    for _ in 0..<99 {
        rig.now += 0.01
        _ = try rig.send(.move(rig.totals))
    }
    #expect(rig.recorder.keys.isEmpty)
}

@Test func aStalledConnectionDoesNotKeepTyping() throws {
    let rig = Rig()
    rig.desk.keyRepeat = (0.1, 0.05)
    try rig.enter()
    try rig.key(0x04, true)
    for _ in 0..<45 {
        rig.now += 0.02
        _ = rig.target.tick(at: rig.now)
    }
    let count = rig.recorder.keys.count
    #expect((4...7).contains(count))
    // Nothing is made up for when it comes back with the release.
    try rig.key(0x04, false)
    #expect(rig.recorder.keys.count == count + 1)
    #expect(rig.recorder.keys.last == .key(a, false, false))
}

@Test func aPointerHeldOnArrivalIsNotMovedAndTurningNeverGoesHome() throws {
    let rig = Rig()
    rig.desk.isPointerHeld = true
    rig.desk.pointerPosition = CGPoint(x: 500, y: 400)
    #expect(try rig.enter() == [.accept])
    #expect(rig.recorder.actions.isEmpty)
    #expect(rig.target.wasPointerHeld)
    for _ in 0..<500 { #expect(try rig.move(-60).isEmpty) }
    #expect(rig.target.isControlled)
    #expect(
        rig.recorder.actions
            == Array(repeating: .move(CGPoint(x: 500, y: 400), -60, 0, nil), count: 500))
}

@Test func aPointerHiddenByTypingStillMovesAndGoesHome() throws {
    let rig = Rig()
    try rig.enter()
    rig.desk.isPointerHidden = true
    for _ in 0..<20 {
        rig.desk.pointerPosition = rig.recorder.position
        try rig.move(20)
    }
    #expect(rig.recorder.position.x > 300)
    for _ in 0..<200 where rig.target.isControlled {
        rig.desk.pointerPosition = rig.recorder.position
        try rig.move(-50)
    }
    #expect(!rig.target.isControlled)
}

@Test func aHiddenPointerThatAGameKeepsPuttingBackNeverReachesAnEdge() throws {
    let rig = Rig()
    try rig.enter()
    rig.desk.isPointerHidden = true
    rig.desk.pointerPosition = CGPoint(x: 500, y: 400)
    for _ in 0..<500 { #expect(try rig.move(-60).isEmpty) }
    #expect(rig.target.isControlled)
}

/// Pushes one way until control ends, and returns what ended it.
private func push(_ rig: Rig, _ x: Int32, _ y: Int32 = 0, times: Int = 200) throws -> [InputEvent] {
    for _ in 0..<times {
        let replies = try rig.move(x, y)
        if !rig.target.isControlled { return replies }
    }
    return []
}

@Test func onlyThePartOfAnEdgeThatIsAnExitLeadsHome() throws {
    let rig = Rig()
    // Only the lower half of the left edge.
    rig.desk.givenExits = [DeskEdgePart(monitor: 1, edge: .left, range: 32768...65535)]
    try rig.enter(position: 6554)
    #expect(try push(rig, -20).isEmpty)
    #expect(rig.recorder.position.x < 1)
    // Down along the edge, and out.
    for _ in 0..<60 { _ = try rig.move(0, 20) }
    #expect(rig.recorder.position.y > 400)
    #expect(try !push(rig, -20).isEmpty)
}

@Test func anyOfSeveralExitsLeadsAway() throws {
    let rig = Rig()
    rig.desk.givenExits = [
        DeskEdgePart(monitor: 1, edge: .left), DeskEdgePart(monitor: 1, edge: .bottom),
    ]
    try rig.enter()
    #expect(try !push(rig, 0, 20).isEmpty)
    #expect(rig.recorder.position.y >= 798)
}

@Test func anExitOnAMonitorThatIsGoneIsIgnored() throws {
    let rig = Rig()
    rig.desk.givenExits = [DeskEdgePart(monitor: 9, edge: .left)]
    try rig.enter()
    #expect(try push(rig, -20).isEmpty)
    #expect(rig.target.isControlled)
}

@Test func thePointerArrivesOnTheMonitorThatThePeerNames() throws {
    let rig = Rig()
    rig.desk.layout = ScreenLayout(screens: [
        CGRect(x: 0, y: 0, width: 1000, height: 800),
        CGRect(x: 1000, y: 0, width: 500, height: 400),
    ])
    _ = try rig.send(.enter(.right, monitor: 2, position: 0))
    #expect(rig.recorder.position.x > 1300 && rig.recorder.position.y == 0)
    // One that was unplugged a moment ago.
    rig.number = 3
    _ = try rig.send(.enter(.right, monitor: 9, position: 0))
    #expect(rig.recorder.position.x > 800 && rig.recorder.position.x < 1000)
}

@Test func noEdgeGivesControlBackBeforeThePeerHasSaidWhich() throws {
    let rig = Rig()
    _ = try rig.send(.enter(.left, monitor: 1, position: 0))
    #expect(try push(rig, -20).isEmpty)
    #expect(rig.target.isControlled)
}
