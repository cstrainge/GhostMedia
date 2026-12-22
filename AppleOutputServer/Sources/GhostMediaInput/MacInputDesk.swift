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
        label: "com.ghostmedia.pointer-picture", qos: .userInteractive)

    // Guarded by lock.
    private var cachedLock = Cached(for: 0.1, readIsLocked)
    private var cachedLayout = Cached(for: 0.25, readLayout)
    private var isHidden = false
    private var hiddenReadAt = 0.0
    private var isReadingHidden = false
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
            if Self.now - hiddenReadAt >= 0.02 { readHidden() }
            return isHidden
        }
    }
    public func checkPointerHeld() -> Bool {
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
        withExtendedLifetime(self) { CFRunLoopRun() }
    }

    private func saw(_ type: CGEventType, _ event: CGEvent) {
        lock.withLock {
            switch type {
            case .tapDisabledByTimeout, .tapDisabledByUserInput:
                if let tap { CGEvent.tapEnable(tap: tap, enable: isWatching) }
            case _ where MacInputEvents.isInjected(event): break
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
