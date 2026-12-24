import AppKit
import CoreGraphics
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaInput

private let mac = [DeskMonitor(id: 1, isMain: true, x: 0, y: 0, width: 1000, height: 800, pixelWidth: 2000, pixelHeight: 1600)]
private let pc = [DeskMonitor(id: 9, isMain: true, x: 0, y: 0, width: 2000, height: 1600, pixelWidth: 2000, pixelHeight: 1600)]

/// Made-up events and a made-up pointer. Nothing here touches the real ones.
private final class Rig {
    final class Pointer { var place = CGPoint(x: 0, y: 400), blocker: String?, isHidden = false, moves = 0, stop: InputSource.End? }
    let pointer = Pointer()
    let source: MacInputSource
    init(natural: Bool = false) throws {
        source = MacInputSource(pointer: SourcePointer(
            place: { [pointer] in pointer.place },
            move: { [pointer] in (pointer.place, pointer.moves) = ($0, pointer.moves + 1) },
            setHidden: { [pointer] in pointer.isHidden = $0 }, blocker: { [pointer] in pointer.blocker },
            mustStop: { [pointer] in pointer.stop }), isScrollingNatural: { natural })
        source.connect(tapping: false)
        source.setDesk(try Desk(
            own: mac, other: pc, place: Desk.defaultPlace(own: mac, other: pc, ownIsClient: false)))
    }
    /// Returns whether apps on this Mac are kept from seeing it.
    @discardableResult func move(_ dx: Int64, at place: CGPoint, taking: Bool = false) -> Bool {
        let event = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved, mouseCursorPosition: place, mouseButton: .left)!
        event.setIntegerValueField(.mouseEventDeltaX, value: dx)
        return source.handle(.mouseMoved, event, isTaking: taking)
    }
    func key(_ code: CGKeyCode, isDown: Bool, taking: Bool = true) -> Bool {
        source.handle(isDown ? .keyDown : .keyUp, CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: isDown)!, isTaking: taking)
    }
    func modifier(_ code: CGKeyCode, flags: UInt64) -> Bool {
        let event = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: true)!
        event.type = .flagsChanged
        event.flags = CGEventFlags(rawValue: flags)
        return source.handle(.flagsChanged, event, isTaking: true)
    }
    func scroll(_ y: Int32, _ x: Int32, units: CGScrollEventUnit = .pixel) throws {
        let event = try #require(CGEvent(
            scrollWheelEvent2Source: nil, units: units, wheelCount: 2, wheel1: y, wheel2: x, wheel3: 0))
        #expect(source.handle(.scrollWheel, event, isTaking: true))
    }
    func sent() -> [InputEvent] { source.takeMessages().map(\.event) }
    func take() throws {
        for _ in 0..<6 { move(-10, at: CGPoint(x: 0, y: 400)) }
        guard case .enter(.right, 9, _)? = sent().first else { Issue.record("never asked"); return }
        try source.receive(InputMessage(control: 2, event: .accept))
        #expect(source.takeEvents() == [.began])
    }
}

@Test func theMacsMouseGoesToTheClientAndComesHome() throws {
    let rig = try Rig()
    #expect(!rig.move(-10, at: CGPoint(x: 300, y: 400)))
    try rig.take()
    #expect(rig.pointer.isHidden && rig.pointer.place == CGPoint(x: 500, y: 400))
    #expect(rig.move(-7, at: rig.pointer.place, taking: true))
    #expect(rig.move(-3, at: rig.pointer.place, taking: true))
    #expect(rig.sent() == [.move(.init(x: -10))])  // Merged.
    // The tap that only watches may report the same movement.
    #expect(!rig.move(-3, at: rig.pointer.place))
    #expect(rig.sent().isEmpty)
    // It wandered off, although it is hidden.
    let moves = rig.pointer.moves
    rig.pointer.place = CGPoint(x: 700, y: 400)
    #expect(rig.move(-1, at: rig.pointer.place, taking: true))
    #expect(rig.pointer.moves == moves + 1 && rig.pointer.place == CGPoint(x: 500, y: 400))
    try rig.source.receive(InputMessage(control: 2, event: .leave(.edge(.right, monitor: 9, position: 32768))))
    #expect(!rig.pointer.isHidden)
    #expect(rig.pointer.place.x == 40 && rig.pointer.place.y > 0)
    guard case .ended(.edge, 1)? = rig.source.takeEvents().first else { Issue.record("not home"); return }
}

@Test func theMacsKeysArriveAsPhysicalKeys() throws {
    let rig = try Rig()
    #expect(!rig.key(0, isDown: true, taking: false))
    try rig.take()
    #expect(rig.key(0, isDown: true) && rig.key(0, isDown: true) && rig.key(0, isDown: false))
    #expect(rig.modifier(0x37, flags: 0x10_0008))  // Left Command.
    #expect(rig.modifier(0x36, flags: 0x10_0018))  // Right Command too.
    #expect(rig.modifier(0x37, flags: 0x10_0010))
    #expect(rig.modifier(0x36, flags: 0))
    #expect(rig.modifier(0x39, flags: 0x1_0000))
    #expect(rig.modifier(0x3F, flags: 0x80_0000))  // Fn.
    func key(_ usage: UInt32, _ isDown: Bool) -> InputEvent { .key(usagePage: 7, usage: usage, isDown: isDown) }
    #expect(rig.sent() == [
        key(4, true), key(4, false), key(0xE3, true), key(0xE7, true), key(0xE3, false), key(0xE7, false),
        key(0x39, true), key(0x39, false),
    ])
}

@Test func volumeKeysAndScrollingGoToTheClient() throws {
    for natural in [false, true] {
        let rig = try Rig(natural: natural)
        try rig.take()
        let volume = NSEvent.otherEvent(
            with: .systemDefined, location: .zero, modifierFlags: .init(rawValue: 0xA00), timestamp: 0,
            windowNumber: 0, context: nil, subtype: 8, data1: 0xA00, data2: -1)!.cgEvent!
        #expect(rig.source.handle(CGEventType(rawValue: 14)!, volume, isTaking: true))
        #expect(rig.sent() == [.key(usagePage: 0x0C, usage: 0xE9, isDown: true)])
        // The same as the client would send for one notch, and back.
        for (vertical, horizontal) in [(120, 0), (0, -240)] as [(Int32, Int32)] {
            var event: CGEvent?
            MacInputEvents(isScrollingNatural: { natural }, post: { event = $0 })
                .scroll(vertical: vertical, horizontal: horizontal, at: .zero)
            // A new event, because macOS keeps the marker on the old one.
            let made = try #require(event)
            try rig.scroll(
                Int32(made.getIntegerValueField(.scrollWheelEventPointDeltaAxis1)),
                Int32(made.getIntegerValueField(.scrollWheelEventPointDeltaAxis2)))
            #expect(rig.sent() == [
                .wheel(vertical: vertical, horizontal: horizontal, isFine: true, .init())
            ])
        }
    }
}

@Test func whatTheClientInjectsIsNeverSentBack() throws {
    let rig = try Rig()
    rig.source.setControlled(true)
    for _ in 0..<20 { rig.move(-10, at: CGPoint(x: 0, y: 400)) }
    #expect(rig.sent().isEmpty)
    rig.source.setControlled(false)
    let event = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved, mouseCursorPosition: CGPoint(x: 0, y: 400), mouseButton: .left)!
    event.setIntegerValueField(.mouseEventDeltaX, value: -10)
    event.setIntegerValueField(.eventSourceUserData, value: MacInputEvents.marker)
    for _ in 0..<20 { _ = rig.source.handle(.mouseMoved, event, isTaking: false) }
    #expect(rig.sent().isEmpty)
}

@Test func losingTheConnectionGivesEverythingBack() throws {
    let rig = try Rig()
    try rig.take()
    #expect(rig.key(0, isDown: true))
    _ = rig.sent()
    #expect(rig.source.disconnect().map(\.event) == [.leave(.ending)])
    #expect(!rig.pointer.isHidden)
    #expect(!rig.key(0, isDown: false, taking: false))
    #expect(!rig.move(-10, at: CGPoint(x: 0, y: 400)))
}

@Test func theClientsRequestWinsOverOurs() throws {
    let rig = try Rig()
    for _ in 0..<6 { rig.move(-10, at: CGPoint(x: 0, y: 400)) }
    #expect(rig.source.yieldToPeer())
    try rig.source.receive(InputMessage(control: 2, event: .refuse(.busy)))  // Its late answer.
    #expect(!rig.source.isActive)
    let other = try Rig()
    try other.take()
    #expect(!other.source.yieldToPeer())
}

@Test func ourRequestWinsIfThisMacOpenedTheConnection() throws {
    let rig = try Rig()
    let desk = try Desk(
        own: mac, other: pc, place: Desk.defaultPlace(own: mac, other: pc, ownIsClient: false))
    _ = rig.source.disconnect()
    rig.source.connect(tapping: false, isClient: true)
    rig.source.setDesk(desk)
    _ = rig.sent()
    for _ in 0..<6 { rig.move(-10, at: CGPoint(x: 0, y: 400)) }
    #expect(rig.source.takeMessages().map(\.control) == [1])
    #expect(!rig.source.yieldToPeer())
    try rig.source.receive(InputMessage(control: 1, event: .accept))
    #expect(rig.pointer.isHidden)
}

@Test func aTrackpadScrollsStraightAndAWheelInNotches() throws {
    let rig = try Rig()
    try rig.take()
    for _ in 0..<2 { try rig.scroll(5, 2) }  // 12.5 each.
    #expect(rig.sent() == [
        .wheel(vertical: 12, horizontal: 0, isFine: true, .init()),
        .wheel(vertical: 13, horizontal: 0, isFine: true, .init()),
    ])
    try rig.scroll(-2, 0, units: .line)
    #expect(rig.sent() == [.wheel(vertical: -240, horizontal: 0, .init())])
}

@Test func aLockedMacOrAPasswordFieldEndsControl() throws {
    for reason in [InputSource.End.locked, .stopped] {
        let rig = try Rig()
        try rig.take()
        rig.source.tick()
        #expect(rig.pointer.isHidden)
        rig.pointer.stop = reason
        rig.source.tick()
        #expect(!rig.pointer.isHidden)
        #expect(rig.source.takeEvents() == [.ended(reason, drifts: 0)])
        guard case .leave = rig.sent().last else { Issue.record("the client was not told"); return }
        // Apps here get everything again.
        #expect(!rig.key(0, isDown: true, taking: false))
    }
}

@Test func aSilentClientLosesControlWithoutTheNetworksHelp() throws {
    let rig = try Rig()
    try rig.take()
    let start = ProcessInfo.processInfo.systemUptime
    // Only the mouse's own timer runs. Nothing is sent or received meanwhile.
    while rig.pointer.isHidden, ProcessInfo.processInfo.systemUptime - start < 3 {
        rig.source.tick()
        usleep(20_000)
    }
    let waited = ProcessInfo.processInfo.systemUptime - start
    #expect(!rig.pointer.isHidden && waited > 0.8 && waited < 1.3)
    #expect(!rig.source.isActive)
}

@Test func aReleaseThatWasNeverSeenDoesNotHoldThePointerHere() throws {
    let rig = try Rig()
    let down = CGEvent(mouseEventSource: nil, mouseType: .leftMouseDown, mouseCursorPosition: CGPoint(x: 500, y: 400), mouseButton: .left)!
    #expect(!rig.source.handle(.leftMouseDown, down, isTaking: false))
    // The client takes control before the button is let go.
    rig.source.setControlled(true)
    let up = CGEvent(mouseEventSource: nil, mouseType: .leftMouseUp, mouseCursorPosition: CGPoint(x: 500, y: 400), mouseButton: .left)!
    #expect(!rig.source.handle(.leftMouseUp, up, isTaking: false))
    rig.source.setControlled(false)
    try rig.take()
}

@Test func aBlockedCrossingSaysWhyOnce() throws {
    let rig = try Rig()
    rig.pointer.blocker = "test"
    for _ in 0..<20 { rig.move(-10, at: CGPoint(x: 0, y: 400)) }
    #expect(rig.sent().isEmpty)
    #expect(rig.source.takeEvents() == [.blocked("test")])
    rig.move(10, at: CGPoint(x: 300, y: 400))
    rig.pointer.blocker = nil
    try rig.take()
}
