import AppKit
import CoreGraphics
import Testing

@testable import GhostMediaInput

private func key(_ usage: UInt32, page: UInt32 = 7) -> MacKey? {
    MacKey(usagePage: page, usage: usage)
}

@Test func usagesNameTheRightKeys() {
    #expect(key(0x04) == .ordinary(0x00))  // A
    #expect(key(0x1D) == .ordinary(0x06))  // Z
    #expect(key(0x1E) == .ordinary(0x12))  // 1
    #expect(key(0x27) == .ordinary(0x1D))  // 0
    #expect(key(0x45) == .ordinary(0x6F))  // F12
    #expect(key(0x52) == .ordinary(0x7E))  // Up
    // Nothing is remapped: Control is Control, and the Windows key is Command.
    #expect(key(0xE0) == .modifier(.leftControl))
    #expect(key(0xE4) == .modifier(.rightControl))
    #expect(key(0xE3) == .modifier(.leftCommand))
    #expect(key(0xE7) == .modifier(.rightCommand))
    #expect(key(0xE6) == .modifier(.rightOption))
    #expect(key(0xE2) == .modifier(.leftOption))
    #expect(key(0xE9, page: 0x0C) == .media(0))
    // Every key of an ordinary keyboard has a meaning, and only these share one: the two
    // usages for backslash, and Print Screen, Scroll Lock and Pause with F13 to F15.
    for usage: UInt32 in 0x04...0x65 { #expect(key(usage) != nil, "\(usage)") }
    #expect(MacKey.codes.count - Set(MacKey.codes.values).count == 4)
}

@Test func eventsCarryTheHeldModifiers() throws {
    var posted: [CGEvent] = []
    var isCapsLockOn = false
    let events = MacInputEvents(
        isScrollingNatural: { false }, capsLock: ({ isCapsLockOn }, { isCapsLockOn.toggle() })
    ) { posted.append($0) }
    let general: CGEventFlags = [
        .maskCommand, .maskShift, .maskControl, .maskAlternate, .maskAlphaShift,
    ]
    func last() throws -> CGEvent { try #require(posted.last) }

    events.key(.modifier(.leftCommand), isDown: true, isRepeat: false)
    #expect(try last().type == .flagsChanged)
    #expect(try last().getIntegerValueField(.keyboardEventKeycode) == 0x37)
    events.key(.modifier(.rightCommand), isDown: true, isRepeat: false)
    events.key(.modifier(.leftCommand), isDown: false, isRepeat: false)
    events.key(.ordinary(0x08), isDown: true, isRepeat: true)
    #expect(try last().type == .keyDown)
    #expect(try last().flags.intersection(general) == .maskCommand)
    #expect(try last().flags.rawValue & 0x18 == 0x10)  // Only the right one is still down.
    #expect(try last().getIntegerValueField(.keyboardEventAutorepeat) == 1)
    events.button(.left, isDown: true, at: .zero, clickCount: 1)
    #expect(try last().flags.contains(.maskCommand))
    events.scroll(vertical: 120, horizontal: 0, at: .zero)
    #expect(try last().flags.contains(.maskCommand))
    events.key(.modifier(.rightCommand), isDown: false, isRepeat: false)
    #expect(try last().flags.intersection(general).isEmpty)

    events.key(.capsLock, isDown: true, isRepeat: false)
    events.key(.capsLock, isDown: false, isRepeat: false)
    events.key(.ordinary(0x00), isDown: true, isRepeat: false)
    #expect(try last().flags.intersection(general) == .maskAlphaShift)
    events.key(.ordinary(0x7E), isDown: true, isRepeat: false)
    #expect(try last().flags.contains([.maskNumericPad, .maskSecondaryFn]))

    events.key(.media(0), isDown: true, isRepeat: false)
    let media = try #require(NSEvent(cgEvent: try last()))
    #expect(media.type == .systemDefined && media.subtype.rawValue == 8)
    #expect(media.data1 == 0x0A00)
    #expect(posted.allSatisfy(MacInputEvents.isInjected))
}
