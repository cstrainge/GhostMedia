import AppKit
import Carbon.HIToolbox
import CoreGraphics
import GhostMediaCursor
import GhostMediaProtocolBridge
import os

/// What the source does to this Mac's pointer, so that tests can stand in for it.
public struct SourcePointer {
    var place: () -> CGPoint?
    var move: (CGPoint) -> Void
    var setHidden: (Bool) -> Void
    /// False while an app hides the pointer or a password field is protected.
    var mayCross: () -> Bool
    /// The session is locked, or a password field became protected during control.
    var mustStop: () -> InputSource.End?

    public static func live(isLocked: @escaping () -> Bool) -> SourcePointer {
        gm_pointer_allow_hiding_in_background()
        return SourcePointer(
            place: { CGEvent(source: nil)?.location },
            move: { CGWarpMouseCursorPosition($0) },
            setHidden: {
                if $0 { CGDisplayHideCursor(CGMainDisplayID()) }
                else { CGDisplayShowCursor(CGMainDisplayID()) }
            },
            mayCross: { !IsSecureEventInputEnabled() && gm_cursor_is_visible() },
            mustStop: {
                if isLocked() { return .locked }
                return IsSecureEventInputEnabled() ? .stopped : nil
            })
    }
}

/// How a trackpad's many small steps are passed on. 120 is one notch of a wheel.
public struct ScrollStyle: Equatable, Sendable {
    /// How far to scroll, compared with this Mac.
    public var amount: Double
    /// Steps are saved up until they make this much.
    public var step: Double
    /// Keep going after the fingers are lifted.
    public var hasMomentum: Bool
    /// Ignore the smaller of two directions.
    public var isStraight: Bool

    public init(
        amount: Double = 1, step: Double = 1, hasMomentum: Bool = true, isStraight: Bool = false
    ) {
        (self.amount, self.step) = (amount, step)
        (self.hasMomentum, self.isStraight) = (hasMomentum, isStraight)
    }
}

/// Lets this Mac's mouse and keyboard control the client. It watches only the mouse until the
/// client accepts control, and takes the keyboard only while it has it. Its own thread never
/// waits for the network, so the mouse comes back in time whatever the connection does.
/// Safe to call from any thread.
public final class MacInputSource: @unchecked Sendable {
    /// How long after control the tap waits for a release that local apps must not see.
    private static let releaseTimeout = 3.0
    private static let maximumDrift: CGFloat = 40

    private let pointer: SourcePointer
    private let isNatural: () -> Bool
    private let lock = NSLock()

    // Guarded by lock.
    private var core: InputSource
    private let outbox = Outbox()
    private var desk: SourceDesk?
    private var isConnected = false
    private var isControlled = false  // By the client, whose movement is not ours to send.
    private var isTaking = false  // The tap that can hide events from apps is on.
    private var parked: CGPoint?  // Nil unless the client is being controlled.
    private var leftFrom = CGPoint.zero
    private var endedAt: Double?
    private var drifts = 0
    private var scrollRemainder = CGVector.zero
    private let scrollStyles: [ScrollStyle]
    private var scrollStyle = 0
    private var scrolled = (events: 0, sent: 0)
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")
    private var events: [Event] = []
    private var taps: Taps?

    public enum Event: Equatable, Sendable {
        case began
        /// `drifts` is how often the hidden pointer had to be put back.
        case ended(InputSource.End, drifts: Int)
        case refused(InputRefusal)
        case noAnswer
    }

    /// Movement that waits to be sent is merged. Everything else keeps its order.
    private final class Outbox {
        var messages: [InputMessage] = []
        func add(_ message: InputMessage) {
            if case .move = message.event, let last = messages.last, last.control == message.control,
                case .move = last.event
            {
                messages.removeLast()
            }
            messages.append(message)
        }
    }

    /// With several styles, each visit with scrolling is followed by one with the next style.
    public init(
        pointer: SourcePointer, scrollStyles: [ScrollStyle] = [ScrollStyle()],
        isScrollingNatural: @escaping () -> Bool = {
            UserDefaults.standard.object(forKey: "com.apple.swipescrolldirection") as? Bool ?? true
        }
    ) {
        self.pointer = pointer
        self.scrollStyles = scrollStyles
        isNatural = isScrollingNatural
        core = InputSource(isClient: false) { [outbox] in outbox.add($0) }
    }

    deinit { taps?.stop() }

    // MARK: - The connection's thread

    /// `tapping` is false in tests, which call `handle` themselves. Without Accessibility this
    /// Mac's mouse simply stays here.
    public func connect(tapping: Bool = true) {
        lock.withLock {
            core.restart()
            (outbox.messages, events) = ([], [])
            (isConnected, isControlled) = (true, false)
            guard tapping, taps == nil else { return }
            taps = Taps(self)
        }
    }

    /// Gives the mouse back. What it returns may still be sent.
    public func disconnect() -> [InputMessage] {
        let ending = lock.withLock { () -> Taps? in
            core.release(.stopped, at: Self.now)
            settle()
            core.forgetHeld()
            settle()
            (isConnected, desk) = (false, nil)
            defer { taps = nil }
            return taps
        }
        ending?.stop()
        return takeMessages()
    }

    public func setDesk(_ desk: Desk?) {
        lock.withLock { self.desk = desk.flatMap(SourceDesk.init) }
    }

    /// While the client controls this Mac, its movement must not be sent back.
    public func setControlled(_ isControlled: Bool) {
        lock.withLock {
            guard self.isControlled != isControlled else { return }
            self.isControlled = isControlled
            core.yield(at: Self.now)
        }
    }

    /// The client asked for control. Returns false if it has to be refused as busy.
    public func yieldToClient() -> Bool {
        lock.withLock {
            core.yield(at: Self.now)
            settle()
            return !core.isControlling
        }
    }

    public func receive(_ message: InputMessage) throws {
        try lock.withLock {
            defer { settle() }
            try core.receive(message, at: Self.now)
        }
    }

    public func takeMessages() -> [InputMessage] {
        lock.withLock {
            defer { outbox.messages = [] }
            return outbox.messages
        }
    }

    public func takeEvents() -> [Event] {
        lock.withLock {
            defer { events = [] }
            return events
        }
    }

    /// Asking for control or having it, so that messages should be sent at once.
    public var isActive: Bool { lock.withLock { core.isControlling || core.isAsking } }

    // MARK: - The tap's thread

    fileprivate func tick() {
        lock.withLock {
            let now = Self.now
            if core.isControlling, let reason = pointer.mustStop() { core.release(reason, at: now) }
            core.tick(at: now)
            settle()
            if let endedAt, now - endedAt > Self.releaseTimeout {
                core.forgetHeld()
                settle()
            }
        }
    }

    /// Returns true if local apps must not see the event. `isTaking` says which tap saw it.
    func handle(_ type: CGEventType, _ event: CGEvent, isTaking: Bool) -> Bool {
        guard !MacInputEvents.isInjected(event) else { return false }
        return lock.withLock {
            // Both taps may see an event while they change over. Only one counts.
            guard isConnected, !isControlled, isTaking == self.isTaking else { return false }
            defer { settle() }
            return handleWhileLocked(type, event, at: Self.now)
        }
    }

    private func handleWhileLocked(_ type: CGEventType, _ event: CGEvent, at now: Double) -> Bool {
        switch type {
        case .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged:
            let x = Int32(clamping: event.getIntegerValueField(.mouseEventDeltaX))
            let y = Int32(clamping: event.getIntegerValueField(.mouseEventDeltaY))
            if let parked {
                core.moved(x: x, y: y, pointer: .init(), at: now)
                // A hidden pointer that wanders could open a hot corner or the Dock.
                if let place = pointer.place(),
                    hypot(place.x - parked.x, place.y - parked.y) > Self.maximumDrift
                {
                    drifts += 1
                    pointer.move(parked)
                }
                return true
            }
            guard let desk else { return false }
            let place = event.location
            var seen = desk.pointer(at: place, moving: CGVector(dx: Double(x), dy: Double(y)), mayCross: true)
            if seen.exit != nil { seen.mayCross = pointer.mayCross() }
            leftFrom = place
            core.moved(x: x, y: y, pointer: seen, at: now)
            return false
        case .leftMouseDown: return core.button(.left, isDown: true, at: now)
        case .leftMouseUp: return core.button(.left, isDown: false, at: now)
        case .rightMouseDown: return core.button(.right, isDown: true, at: now)
        case .rightMouseUp: return core.button(.right, isDown: false, at: now)
        case .otherMouseDown, .otherMouseUp:
            let number = event.getIntegerValueField(.mouseEventButtonNumber)
            guard let button = InputButton(rawValue: UInt32(clamping: number + 1)) else {
                return core.isControlling
            }
            return core.button(button, isDown: type == .otherMouseDown, at: now)
        case .scrollWheel: return scroll(event)
        case .keyDown, .keyUp:
            let code = CGKeyCode(event.getIntegerValueField(.keyboardEventKeycode))
            let usage = MacKey.usage(ofKeyCode: code)
            return core.key(
                .init(page: usage == nil ? 0 : 7, usage: usage ?? UInt32(code)),
                isDown: type == .keyDown)
        case .flagsChanged: return modifier(event)
        default:
            if type.rawValue == 14 { return media(event) }
            return core.isControlling  // Gestures and the like.
        }
    }

    private func scroll(_ event: CGEvent) -> Bool {
        guard core.isControlling else { return false }
        // The opposite of what `MacInputEvents.scroll` does.
        let style = scrollStyles[scrollStyle]
        let scale = (isNatural() ? -1.0 : 1.0) * 120 / MacInputEvents.pointsPerNotch * style.amount
        scrolled.events += 1
        if event.getIntegerValueField(.scrollWheelEventScrollPhase) == 1 { scrollRemainder = .zero }
        if !style.hasMomentum, event.getIntegerValueField(.scrollWheelEventMomentumPhase) != 0 {
            return true
        }
        var dy = event.getDoubleValueField(.scrollWheelEventPointDeltaAxis1)
        var dx = event.getDoubleValueField(.scrollWheelEventPointDeltaAxis2)
        if style.isStraight { if abs(dy) >= abs(dx) { dx = 0 } else { dy = 0 } }
        scrollRemainder.dy += dy * scale
        scrollRemainder.dx -= dx * scale
        let y = (scrollRemainder.dy / style.step).rounded(.towardZero) * style.step
        let x = (scrollRemainder.dx / style.step).rounded(.towardZero) * style.step
        if x != 0 || y != 0 { scrolled.sent += 1 }
        scrollRemainder.dy -= y
        scrollRemainder.dx -= x
        return core.wheel(vertical: Int32(y), horizontal: Int32(x))
    }

    private func modifier(_ event: CGEvent) -> Bool {
        let code = UInt16(event.getIntegerValueField(.keyboardEventKeycode))
        if code == 0x39 {  // Caps Lock is reported once for each press.
            guard core.isControlling else { return false }
            let key = InputSource.Key(page: 7, usage: 0x39)
            _ = core.key(key, isDown: true)
            return core.key(key, isDown: false)
        }
        guard let modifier = MacKey.Modifier(rawValue: code),
            let usage = MacKey.usage(ofKeyCode: code)
        else { return core.isControlling }  // Fn.
        // The flags without the general one say which side is down.
        let side = modifier.flags.rawValue & 0xFFFF
        return core.key(.init(page: 7, usage: usage), isDown: event.flags.rawValue & side != 0)
    }

    private func media(_ event: CGEvent) -> Bool {
        guard core.isControlling || core.isHolding, let event = NSEvent(cgEvent: event),
            event.subtype.rawValue == 8
        else { return core.isControlling }
        let type = event.data1 >> 16 & 0xFFFF, state = event.data1 >> 8 & 0xFF
        let usage = MacKey.usage(ofMedia: type)
        return core.key(
            .init(page: usage == nil ? 0 : 0x0C, usage: usage ?? UInt32(0x10000 + type)),
            isDown: state == 0xA)
    }

    /// Makes the pointer and the taps follow what the rules decided. Called with the lock held.
    private func settle() {
        for news in core.takeNews() {
            switch news {
            case .began:
                let place = desk?.parkingPlace(near: leftFrom) ?? leftFrom
                (parked, drifts, scrollRemainder, endedAt) = (place, 0, .zero, nil)
                setTaking(true)
                pointer.setHidden(true)
                pointer.move(place)
                events.append(.began)
            case .ended(let reason):
                parked = nil
                endedAt = Self.now
                if scrolled.events > 0 {
                    Self.log.notice("scroll style \(self.scrollStyle + 1): \(self.scrolled.events) steps seen, \(self.scrolled.sent) sent")
                    scrolled = (0, 0)
                    scrollStyle = (scrollStyle + 1) % scrollStyles.count
                }
                var home = desk?.inside(leftFrom) ?? leftFrom
                if case .edge(let left) = reason, let place = desk?.home(from: left) { home = place }
                pointer.move(home)
                pointer.setHidden(false)
                events.append(.ended(reason, drifts: drifts))
            case .refused(let reason): events.append(.refused(reason))
            case .noAnswer: events.append(.noAnswer)
            }
        }
        if endedAt != nil, !core.isHolding {
            endedAt = nil
            setTaking(false)
        }
    }

    private func setTaking(_ isTaking: Bool) {
        self.isTaking = isTaking
        taps?.setTaking(isTaking)
    }

    private static var now: Double { ProcessInfo.processInfo.systemUptime }

    // MARK: - Taps

    /// Two taps on one thread: one that only watches the mouse, and one that can hide the mouse
    /// and keyboard from apps, which is on only during control.
    private final class Taps: @unchecked Sendable {
        private final class Tap {
            weak var owner: MacInputSource?
            let isTaking: Bool
            var port: CFMachPort?
            init(_ owner: MacInputSource, isTaking: Bool) { (self.owner, self.isTaking) = (owner, isTaking) }
        }

        private let watching, taking: Tap
        private weak var owner: MacInputSource?
        private let ready = DispatchSemaphore(value: 0)
        private var loop: CFRunLoop?

        /// Nil if macOS does not allow it.
        init?(_ owner: MacInputSource) {
            self.owner = owner
            watching = Tap(owner, isTaking: false)
            taking = Tap(owner, isTaking: true)
            guard AXIsProcessTrusted() else { return nil }
            let mouse: [CGEventType] = [
                .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged,
                .leftMouseDown, .leftMouseUp, .rightMouseDown, .rightMouseUp, .otherMouseDown,
                .otherMouseUp,
            ]
            guard
                Self.open(watching, .listenOnly, mouse.reduce(0) { $0 | 1 << CGEventMask($1.rawValue) }),
                Self.open(taking, .defaultTap, ~0)
            else {
                close()
                return nil
            }
            CGEvent.tapEnable(tap: taking.port!, enable: false)
            let thread = Thread { [self] in run() }
            thread.name = "GhostMedia mouse"
            thread.qualityOfService = .userInteractive
            thread.start()
            ready.wait()
        }

        func setTaking(_ isTaking: Bool) {
            if let port = taking.port { CGEvent.tapEnable(tap: port, enable: isTaking) }
        }

        func stop() {
            close()
            if let loop { CFRunLoopStop(loop) }
        }

        private func close() {
            for tap in [watching, taking] {
                if let port = tap.port {
                    CGEvent.tapEnable(tap: port, enable: false)
                    CFMachPortInvalidate(port)
                }
            }
        }

        private func run() {
            let loop = CFRunLoopGetCurrent()
            for tap in [watching, taking] {
                CFRunLoopAddSource(loop, CFMachPortCreateRunLoopSource(nil, tap.port, 0), .commonModes)
            }
            let timer = CFRunLoopTimerCreateWithHandler(nil, 0, 0.05, 0, 0) {
                [weak owner, watching] _ in
                // A stop that came before the loop ran would be lost.
                guard CFMachPortIsValid(watching.port) else { return CFRunLoopStop(loop) }
                owner?.tick()
            }
            CFRunLoopAddTimer(loop, timer, .commonModes)
            self.loop = loop
            ready.signal()
            CFRunLoopRun()
            CFRunLoopTimerInvalidate(timer)
        }

        private static func open(
            _ tap: Tap, _ options: CGEventTapOptions, _ mask: CGEventMask
        ) -> Bool {
            tap.port = CGEvent.tapCreate(
                tap: .cgSessionEventTap, place: .headInsertEventTap, options: options,
                eventsOfInterest: mask,
                callback: { _, type, event, context in
                    let tap = Unmanaged<Tap>.fromOpaque(context!).takeUnretainedValue()
                    if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput {
                        tap.owner?.turnedOff(isTaking: tap.isTaking)
                        return nil
                    }
                    let isOurs = tap.owner?.handle(type, event, isTaking: tap.isTaking) ?? false
                    return isOurs ? nil : Unmanaged.passUnretained(event)
                }, userInfo: Unmanaged.passUnretained(tap).toOpaque())
            return tap.port != nil
        }

        func turnOnAgain(isTaking: Bool) {
            if let port = (isTaking ? taking : watching).port { CGEvent.tapEnable(tap: port, enable: true) }
        }
    }

    /// macOS turned a tap off, for example because it was slow.
    private func turnedOff(isTaking: Bool) {
        lock.withLock {
            guard !isTaking || self.isTaking else { return }  // We turned it off.
            taps?.turnOnAgain(isTaking: isTaking)
        }
    }
}
