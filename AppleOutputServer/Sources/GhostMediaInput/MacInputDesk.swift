import AppKit
import ApplicationServices
import GhostMediaCursor
import GhostMediaProtocolBridge
import IOKit.pwr_mgt

/// What the target needs to know about this Mac. Answers that are slow to get are kept for a
/// moment. Safe to call from any thread.
public final class MacInputDesk: InputTargetEnvironment, @unchecked Sendable {
    /// Which edge leads to the client. Version 1 has the Mac on the client's right.
    public let homeEdge = InputEdge.left

    private struct Cached<Value> {
        let lifetime: Double
        let read: () -> Value
        private var value: Value?
        private var time = 0.0

        init(for lifetime: Double, _ read: @escaping () -> Value) {
            (self.lifetime, self.read) = (lifetime, read)
        }
        mutating func get(at now: Double) -> Value {
            if let value, now - time < lifetime { return value }
            let new = read()
            (value, time) = (new, now)
            return new
        }
    }

    private let lock = NSLock()
    private let watcher = LocalMouseWatcher()
    private let pointerQueue = DispatchQueue(
        label: "com.ghostmedia.pointer-check", qos: .userInteractive)

    // Guarded by lock.
    private var cachedLock = Cached(for: 0.1, readIsLocked)
    private var cachedLayout = Cached(for: 0.25, readLayout)
    private var isHidden = false
    private var hiddenReadAt = 0.0
    private var isReadingHidden = false
    private var isLockedInPlace = false
    private var nudgedAt = -Double.infinity
    private var keyCount: UInt32 = 0
    private var wokeAt = 0.0
    private var activity = IOPMAssertionID(0)

    public init() {
        // The first look is slow, so it is done before control begins.
        lock.withLock { readHidden() }
    }

    public var isLocked: Bool { lock.withLock { cachedLock.get(at: Self.now) } }
    public var layout: ScreenLayout? { lock.withLock { cachedLayout.get(at: Self.now) } }
    public var isPointerHeld: Bool {
        lock.withLock {
            let now = Self.now
            if now - hiddenReadAt >= 0.02 { readHidden() }
            if now - nudgedAt >= (isHidden || isLockedInPlace ? 1 : 0.25) {
                nudgedAt = now
                pointerQueue.async { [self] in nudge() }
            }
            // A pointer that can be seen may be locked all the same. One that is hidden but
            // not locked may belong to a game that keeps putting it back.
            return isLockedInPlace || isHidden
        }
    }
    public func checkPointerHeld() -> Bool {
        if pointerQueue.sync(execute: nudge) { return true }
        // Typing hides the pointer until it moves, which it just has. Give macOS a moment.
        if Self.readIsHidden() { usleep(10_000) }
        let isHidden = Self.readIsHidden()
        lock.withLock { (self.isHidden, hiddenReadAt) = (isHidden, Self.now) }
        return isHidden
    }
    public var doubleClickInterval: Double { NSEvent.doubleClickInterval }
    public var keyRepeat: (delay: Double, interval: Double) {
        (NSEvent.keyRepeatDelay, NSEvent.keyRepeatInterval)
    }
    public var pointerPosition: CGPoint? { CGEvent(source: nil)?.location }

    public func controlChanged(isControlled: Bool) {
        watcher.setWatching(isControlled)
        guard isControlled else { return }
        lock.withLock {
            keyCount = Self.keyPresses
            readHidden()
            (isLockedInPlace, nudgedAt) = (false, -.infinity)
            stayAwake(at: Self.now)
        }
    }

    public func takeLocalInput() -> LocalInput {
        var input = watcher.take()
        lock.withLock {
            // The count may include our own keys, so it is only for when they cannot be told
            // apart. Then the first key ends control, which is annoying but safe.
            let count = Self.keyPresses
            if count != keyCount, !watcher.seesKeys { input.isPressed = true }
            keyCount = count
            let now = Self.now
            if now - wokeAt > 20 { stayAwake(at: now) }
        }
        return input
    }

    /// Looks again without making the client's movement wait. Called with the lock held.
    private func readHidden() {
        guard !isReadingHidden else { return }
        isReadingHidden = true
        pointerQueue.async { [self] in
            let isHidden = Self.readIsHidden()
            lock.withLock {
                self.isHidden = isHidden
                hiddenReadAt = Self.now
                isReadingHidden = false
            }
        }
    }

    /// Moves the pointer a little as a mouse would, and back. Only a pointer that an app has
    /// locked stays where it is. Keeps the last answer when it cannot tell.
    /// Runs on the pointer queue. Movement sent meanwhile is not lost, because the nudge takes
    /// back exactly what it added.
    @discardableResult
    private func nudge() -> Bool {
        lock.withLock { nudgedAt = Self.now }
        let last = lock.withLock { isLockedInPlace }
        // During a drag it would look like a move without the button.
        guard !Self.isAnyButtonDown, let before = pointerPosition,
            let screen = layout?.nearestScreen(to: before)
        else { return last }
        let step: Int32 = before.x < screen.midX ? 2 : -2
        guard let counts = watcher.nudge(by: step), let after = pointerPosition else { return last }
        let isLocked = hypot(after.x - before.x, after.y - before.y) < 0.5
        // Put it back, and take back what the nudge told apps. That can be far more than the
        // step: macOS adds how far the pointer went by other means since the last nudge.
        // It keeps the modifier flags that macOS gives it, so held modifiers stay held.
        let undo = CGEvent(
            mouseEventSource: CGEventSource(stateID: .hidSystemState), mouseType: .mouseMoved,
            mouseCursorPosition: before, mouseButton: .left)
        undo?.setIntegerValueField(.mouseEventDeltaX, value: -Int64(counts.dx.rounded()))
        undo?.setIntegerValueField(.mouseEventDeltaY, value: -Int64(counts.dy.rounded()))
        undo?.setIntegerValueField(.eventSourceUserData, value: MacInputEvents.marker)
        undo?.post(tap: .cghidEventTap)
        lock.withLock { isLockedInPlace = isLocked }
        return isLocked
    }

    private static var isAnyButtonDown: Bool {
        [CGMouseButton.left, .right, .center].contains {
            CGEventSource.buttonState(.combinedSessionState, button: $0)
        }
    }

    private static func readIsHidden() -> Bool {
        !gm_cursor_is_visible() || !PointerPicture.isShown
    }

    /// Asks macOS to let this app control the Mac, and may show its message. Returns whether
    /// it is allowed already.
    public static func requestAccess() -> Bool {
        AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
    }

    /// Wakes the display, and keeps it and the screen lock from acting as if nobody is here.
    private func stayAwake(at now: Double) {
        wokeAt = now
        IOPMAssertionDeclareUserActivity(
            "GhostMedia is being controlled" as CFString, kIOPMUserActiveLocal, &activity)
    }

    /// Only how many keys were pressed on this Mac, never which.
    private static var keyPresses: UInt32 {
        CGEventSource.counterForEventType(.hidSystemState, eventType: .keyDown)
            &+ CGEventSource.counterForEventType(.hidSystemState, eventType: .flagsChanged)
    }

    private static func readIsLocked() -> Bool {
        guard let session = CGSessionCopyCurrentDictionary() as? [String: Any] else { return true }
        let isOnScreen = session[kCGSessionOnConsoleKey as String] as? Bool ?? false
        return !isOnScreen || session["CGSSessionScreenIsLocked"] as? Bool ?? false
    }

    private static func readLayout() -> ScreenLayout? {
        guard AXIsProcessTrusted() else { return nil }
        var displays = [CGDirectDisplayID](repeating: 0, count: 16)
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(16, &displays, &count) == .success else { return nil }
        let main = CGMainDisplayID()
        let active = displays.prefix(Int(count))
        return ScreenLayout(
            screens: ([main] + active.filter { $0 != main }).map { CGDisplayBounds($0) })
    }

    private static var now: Double { ProcessInfo.processInfo.systemUptime }
}

/// Notices this Mac's own mouse, trackpad and keyboard while the client is in control. It only
/// looks on, and never at which key.
private final class LocalMouseWatcher: @unchecked Sendable {
    private let lock = NSLock()

    // Guarded by lock.
    private var tap: CFMachPort?
    private var isStarted = false
    private var isWatching = false
    private var input = LocalInput()
    private var isNudging = false
    private var nudged: CGVector?

    private let arrived = DispatchSemaphore(value: 0)
    private let ready = DispatchSemaphore(value: 0)

    /// Moves the pointer sideways as a mouse would, waits until macOS has done it, and returns
    /// the movement that apps were told. Nil if that did not happen in time.
    func nudge(by step: Int32) -> CGVector? {
        if lock.withLock({ tap == nil }) {
            // Its thread has only just started.
            guard ready.wait(timeout: .now() + 0.1) == .success else { return nil }
        }
        while arrived.wait(timeout: .now()) == .success {}
        lock.withLock { (isNudging, nudged) = (true, nil) }
        defer { lock.withLock { isNudging = false } }
        guard gm_pointer_move_relative(step, 0),
            arrived.wait(timeout: .now() + 0.03) == .success
        else { return nil }
        return lock.withLock { nudged }
    }

    /// Whether it is running and macOS lets it see keys. Needs Accessibility or Input Monitoring.
    var seesKeys: Bool { lock.withLock { tap != nil } && CGPreflightListenEventAccess() }

    func take() -> LocalInput {
        lock.withLock {
            defer { input = LocalInput() }
            return input
        }
    }

    func setWatching(_ isWatching: Bool) {
        let isFirst = lock.withLock { () -> Bool in
            self.isWatching = isWatching
            input = LocalInput()
            if let tap { CGEvent.tapEnable(tap: tap, enable: isWatching) }
            guard isWatching, !isStarted else { return false }
            isStarted = true
            return true
        }
        guard isFirst else { return }
        let thread = Thread { [self] in run() }
        thread.name = "GhostMedia local mouse"
        thread.start()
    }

    private func run() {
        let types: [CGEventType] = [
            .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged,
            .leftMouseDown, .rightMouseDown, .otherMouseDown, .keyDown, .flagsChanged,
        ]
        let created = CGEvent.tapCreate(
            tap: .cgSessionEventTap, place: .headInsertEventTap, options: .listenOnly,
            eventsOfInterest: types.reduce(0) { $0 | 1 << $1.rawValue },
            callback: { _, type, event, context in
                Unmanaged<LocalMouseWatcher>.fromOpaque(context!).takeUnretainedValue()
                    .saw(type, event)
                return Unmanaged.passUnretained(event)
            },
            userInfo: Unmanaged.passUnretained(self).toOpaque())
        guard let created else {
            lock.withLock { isStarted = false }  // Tried again the next time.
            return
        }
        CFRunLoopAddSource(
            CFRunLoopGetCurrent(), CFMachPortCreateRunLoopSource(nil, created, 0), .commonModes)
        lock.withLock {
            tap = created
            CGEvent.tapEnable(tap: created, enable: isWatching)
        }
        ready.signal()
        withExtendedLifetime(self) { CFRunLoopRun() }
    }

    private func saw(_ type: CGEventType, _ event: CGEvent) {
        lock.withLock {
            switch type {
            case .tapDisabledByTimeout, .tapDisabledByUserInput:
                if let tap { CGEvent.tapEnable(tap: tap, enable: isWatching) }
            case _ where MacInputEvents.isInjected(event): break
            case .mouseMoved
                where event.getIntegerValueField(.eventSourceUnixProcessID) == Int64(getpid()):
                // Our nudge, which cannot carry our mark.
                guard isNudging, nudged == nil else { break }
                nudged = CGVector(
                    dx: event.getDoubleValueField(.mouseEventDeltaX),
                    dy: event.getDoubleValueField(.mouseEventDeltaY))
                arrived.signal()
            case .leftMouseDown, .rightMouseDown, .otherMouseDown, .keyDown, .flagsChanged:
                input.isPressed = true
            default:
                input.movement += hypot(
                    event.getDoubleValueField(.mouseEventDeltaX),
                    event.getDoubleValueField(.mouseEventDeltaY))
            }
        }
    }
}
