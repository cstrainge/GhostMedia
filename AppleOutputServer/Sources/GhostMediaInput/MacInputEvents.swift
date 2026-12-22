import CoreGraphics
import Foundation
import GhostMediaProtocolBridge

/// Builds the macOS events for injected input and hands them to `post`, so tests can look at
/// them without moving the pointer.
public final class MacInputEvents: InputInjector {
    /// Marks our own events, so that this computer never forwards or reacts to them.
    public static let marker: Int64 = 0x474D_494E

    /// Points for one notch of the wheel (tune).
    private static let pointsPerNotch = 48.0

    private let source: CGEventSource?
    private let isScrollingNatural: () -> Bool
    private let post: (CGEvent) -> Void
    private var scrollRemainder = CGVector.zero

    /// Posts to this Mac, with its owner's scrolling direction. Needs Accessibility.
    public static func live() -> MacInputEvents {
        MacInputEvents(isScrollingNatural: {
            UserDefaults.standard.object(forKey: "com.apple.swipescrolldirection") as? Bool ?? true
        }) { $0.post(tap: .cghidEventTap) }
    }

    /// Whether an event came from here.
    public static func isInjected(_ event: CGEvent) -> Bool {
        event.getIntegerValueField(.eventSourceUserData) == marker
    }

    public init(
        isScrollingNatural: @escaping () -> Bool, post: @escaping (CGEvent) -> Void
    ) {
        source = CGEventSource(stateID: .hidSystemState)
        self.isScrollingNatural = isScrollingNatural
        self.post = post
    }

    public func move(
        to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?
    ) {
        let type: CGEventType =
            switch held {
            case nil: .mouseMoved
            case .left: .leftMouseDragged
            case .right: .rightMouseDragged
            default: .otherMouseDragged
            }
        guard
            let event = CGEvent(
                mouseEventSource: source, mouseType: type, mouseCursorPosition: position,
                mouseButton: Self.number(held ?? .left))
        else { return }
        // Apps that hold the pointer read only these.
        event.setIntegerValueField(.mouseEventDeltaX, value: Int64(countsX))
        event.setIntegerValueField(.mouseEventDeltaY, value: Int64(countsY))
        send(event)
    }

    public func button(
        _ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int
    ) {
        let type: CGEventType =
            switch button {
            case .left: isDown ? .leftMouseDown : .leftMouseUp
            case .right: isDown ? .rightMouseDown : .rightMouseUp
            default: isDown ? .otherMouseDown : .otherMouseUp
            }
        guard
            let event = CGEvent(
                mouseEventSource: source, mouseType: type, mouseCursorPosition: position,
                mouseButton: Self.number(button))
        else { return }
        event.setIntegerValueField(.mouseEventClickState, value: Int64(clickCount))
        send(event)
    }

    public func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {
        // macOS counts leftward as positive, the opposite of the protocol.
        let direction = isScrollingNatural() ? -1.0 : 1.0
        let scale = direction * Self.pointsPerNotch / 120
        scrollRemainder.dy += Double(vertical) * scale
        scrollRemainder.dx -= Double(horizontal) * scale
        let y = scrollRemainder.dy.rounded(.towardZero)
        let x = scrollRemainder.dx.rounded(.towardZero)
        guard x != 0 || y != 0 else { return }
        scrollRemainder.dy -= y
        scrollRemainder.dx -= x
        guard
            let event = CGEvent(
                scrollWheelEvent2Source: source, units: .pixel, wheelCount: 2, wheel1: Int32(y),
                wheel2: Int32(x), wheel3: 0)
        else { return }
        event.location = position
        send(event)
    }

    private func send(_ event: CGEvent) {
        event.setIntegerValueField(.eventSourceUserData, value: Self.marker)
        post(event)
    }

    private static func number(_ button: InputButton) -> CGMouseButton {
        CGMouseButton(rawValue: button.rawValue - 1)!
    }
}
