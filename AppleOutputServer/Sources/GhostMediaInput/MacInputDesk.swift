import AppKit
import ApplicationServices
import GhostMediaCursor
import GhostMediaProtocolBridge
import os

/// Whether this user has the screen, and whether it is locked. If macOS does not say, assume the worst.
struct ScreenSession: Equatable {
    var isSwitchedOut = true
    var isLocked = true

    init(_ session: [String: Any]?) {
        guard let session else { return }
        isSwitchedOut = !(session[kCGSessionOnConsoleKey as String] as? Bool ?? false)
        isLocked = session["CGSSessionScreenIsLocked"] as? Bool ?? false
    }
}

/// Decides about keys that macOS has counted but the tap has not shown yet. The tap can be a
/// little later than the count.
struct UnseenKeys {
    static let patience = 0.25
    private var deadline: Double?

    /// True once it is clear that the tap cannot see keys, so that this may be the Mac's own.
    mutating func isPress(isCounted: Bool, seesKeys: Bool, at now: Double) -> Bool {
        guard !seesKeys else {
            deadline = nil
            return false
        }
        if isCounted, deadline == nil { deadline = now + Self.patience }
        guard let time = deadline, now >= time else { return false }
        deadline = nil
        return true
    }
}

/// What the target needs to know about this Mac. Answers that are slow to get are kept for a
/// moment. Safe to call from any thread.
public final class MacInputDesk: InputTargetEnvironment, @unchecked Sendable {
    public var monitors: [DeskMonitor] { MacMonitor.desk(MacMonitor.current()) }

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
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")
    private let pointerQueue = DispatchQueue(
        label: "com.ghostmedia.pointer-check", qos: .userInteractive)

    // Guarded by lock.
    private var cachedSession = Cached(for: 0.1, readSession)
    private var cachedLayout = Cached(for: 0.25, readLayout)
    private var isHidden = false
    private var hiddenReadAt = 0.0
    private var isReadingHidden = false
    private var wasHidden = false
    private var isLockedInPlace = false
    private var nudgedAt = -Double.infinity
    private var keyCount: UInt32 = 0
    private var unseenKeys = UnseenKeys()
    private let waker = DisplayWaker()

    public init() {
        // The first look is slow, so it is done before control begins.
        lock.withLock { readHidden() }
    }

    public var isSwitchedOut: Bool { session.isSwitchedOut }
    /// This Mac's own mouse and keyboard stay here then, because its user has to unlock it.
    public var keepsOwnInput: Bool { session.isSwitchedOut || session.isLocked }
    private var session: ScreenSession { lock.withLock { cachedSession.get(at: Self.now) } }
    public var layout: ScreenLayout? { lock.withLock { cachedLayout.get(at: Self.now) } }
    public var isPointerHeld: Bool {
        lock.withLock {
            let now = Self.now
            if now - hiddenReadAt >= 0.02 { readHidden() }
            // An app that has just hidden the pointer may have locked it too.
            let isNews = isHidden && !wasHidden
            wasHidden = isHidden
            if isNews || now - nudgedAt >= (isLockedInPlace ? 1 : 0.25) {
                nudgedAt = now
                pointerQueue.async { [self] in checkLock() }
            }
            // Hidden is not held: typing hides the pointer too.
            return isLockedInPlace
        }
    }
    public var isPointerHidden: Bool { lock.withLock { isHidden } }
    public func checkPointerHeld() -> Bool {
        pointerQueue.sync(execute: checkLock)
    }
    public var doubleClickInterval: Double { NSEvent.doubleClickInterval }
    public var keyRepeat: (delay: Double, interval: Double) {
        (NSEvent.keyRepeatDelay, NSEvent.keyRepeatInterval)
    }
    public var pointerPosition: CGPoint? { CGEvent(source: nil)?.location }

    public func controlChanged(isControlled: Bool) {
        watcher.setWatching(isControlled)
        Self.log.notice("""
            \(isControlled ? "arrived" : "left", privacy: .public), screen locked: \
            \(self.session.isLocked ? "yes" : "no", privacy: .public)
            """)
        guard isControlled else { return lock.withLock { waker.end() } }
        lock.withLock {
            keyCount = Self.keyPresses
            unseenKeys = UnseenKeys()
            readHidden()
            (isLockedInPlace, nudgedAt) = (false, -.infinity)
            waker.begin()
        }
    }

    public func takeLocalInput() -> LocalInput {
        var input = watcher.take()
        lock.withLock {
            // The count may include our own keys, so it is only for when they cannot be told
            // apart. Then the first key ends control, which is annoying but safe.
            let count = Self.keyPresses
            if unseenKeys.isPress(isCounted: count != keyCount, seesKeys: watcher.seesKeys, at: Self.now) {
                input.isPressed = true
                watcher.startOver()
            }
            keyCount = count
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

    /// Finds out whether an app has locked the pointer. Runs on the pointer queue. Keeps the
    /// last answer when it cannot tell.
    @discardableResult
    private func checkLock() -> Bool {
        let last = lock.withLock { () -> Bool in
            nudgedAt = Self.now
            return isLockedInPlace
        }
        guard var isLocked = nudge() else { return last }
        // Movement sent at the same moment can make a free pointer seem to stay where it was,
        // so it takes three nudges to believe that. A mistake would freeze the pointer.
        for _ in 0..<2 where isLocked && !last { isLocked = nudge() ?? false }
        lock.withLock { isLockedInPlace = isLocked }
        return isLocked
    }

    /// Moves the pointer a little as a mouse would, and back, and returns whether it stayed
    /// where it was. Movement sent meanwhile is not lost, because the nudge takes back exactly
    /// what it added. Nil if it cannot tell.
    private func nudge() -> Bool? {
        // During a drag it would look like a move without the button.
        guard !Self.isAnyButtonDown, let before = pointerPosition,
            let screen = layout?.nearestScreen(to: before)
        else { return nil }
        let step: Int32 = before.x < screen.midX ? 2 : -2
        guard let counts = watcher.nudge(by: step), let after = pointerPosition else { return nil }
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

    /// The same without asking the user.
    public static func hasAccess() -> Bool { AXIsProcessTrusted() }

    /// Only how many keys were pressed on this Mac, never which.
    private static var keyPresses: UInt32 {
        CGEventSource.counterForEventType(.hidSystemState, eventType: .keyDown)
            &+ CGEventSource.counterForEventType(.hidSystemState, eventType: .flagsChanged)
    }

    private static func readSession() -> ScreenSession {
        ScreenSession(CGSessionCopyCurrentDictionary() as? [String: Any])
    }

    private static func readLayout() -> ScreenLayout? {
        guard AXIsProcessTrusted() else { return nil }
        return ScreenLayout(monitors: MacMonitor.current().map { ($0.id, $0.frame) })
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
    private var unmarkedRepeats = 0
    private var hasSeenKey = false  // Anybody's, since control began.
    private var nudged: CGVector?

    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")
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
    /// macOS may keep answering no to an app that got the permission while it was running, so a
    /// key that has arrived counts for more than the answer.
    var seesKeys: Bool {
        let (isRunning, hasSeenKey) = lock.withLock { (tap != nil, hasSeenKey) }
        return isRunning && (hasSeenKey || CGPreflightListenEventAccess())
    }

    /// Watches anew the next time, because this tap does not see keys.
    func startOver() {
        lock.withLock {
            guard let old = tap else { return }
            (tap, isStarted) = (nil, false)
            CFMachPortInvalidate(old)  // Its thread ends with it.
        }
    }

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
            if !isWatching, unmarkedRepeats > 0 {
                Self.log.notice("ignored \(self.unmarkedRepeats) key repeats without our mark")
            }
            (unmarkedRepeats, hasSeenKey) = (0, false)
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
            if type == .keyDown || type == .flagsChanged { hasSeenKey = true }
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
            case .keyDown where event.getIntegerValueField(.keyboardEventAutorepeat) != 0:
                // Every use of this Mac's own keyboard begins with a press that is not a repeat,
                // so a repeat never has to count.
                unmarkedRepeats += 1
            case .flagsChanged where MacKey.Modifier(rawValue: UInt16(
                truncatingIfNeeded: event.getIntegerValueField(.keyboardEventKeycode))) == nil:
                // Arrows and Delete carry the Fn flag, and macOS may answer with an Fn event of
                // its own. Only the ordinary modifiers count.
                break
            case _ where event.getIntegerValueField(.eventSourceUnixProcessID) == Int64(getpid()):
                Self.log.notice("ignored our own event without our mark, type \(type.rawValue)")
            case .leftMouseDown, .rightMouseDown, .otherMouseDown, .keyDown, .flagsChanged:
                if !input.isPressed {
                    // The kind of event and whether hardware sent it, never which key.
                    let sender = event.getIntegerValueField(.eventSourceUnixProcessID)
                    Self.log.notice("""
                        this Mac's own input: type \(type.rawValue), from \
                        \(sender == 0 ? "hardware" : "another app", privacy: .public)
                        """)
                }
                input.isPressed = true
            default:
                input.movement += hypot(
                    event.getDoubleValueField(.mouseEventDeltaX),
                    event.getDoubleValueField(.mouseEventDeltaY))
            }
        }
    }
}
