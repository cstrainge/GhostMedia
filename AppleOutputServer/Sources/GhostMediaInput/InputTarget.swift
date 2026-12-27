import CoreGraphics
import GhostMediaProtocolBridge

/// What the target does to this computer. Nothing else in this module touches it.
public protocol InputInjector: AnyObject {
    /// Moves the pointer. The counts are the mouse's own movement, for apps that hold the
    /// pointer; the position is where the visible pointer belongs. `held` is the button
    /// pressed first among those still down.
    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?)
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int)
    /// 120 is one notch, away from the user or rightward.
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint)
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool)
}

/// What the target has to know about this computer. It is asked again for every event, so
/// each answer must be quick.
public protocol InputTargetEnvironment: AnyObject {
    /// Another user has the screen, so input would not reach this one. A locked screen does not
    /// count: its user may type the password from the peer.
    var isSwitchedOut: Bool { get }
    /// Nil while input cannot be injected, for example without Accessibility.
    var layout: ScreenLayout? { get }
    /// The same monitors, as the peer is told about them. Empty while there is none.
    var monitors: [DeskMonitor] { get }
    /// An app has locked the pointer in place, so an edge means nothing.
    /// The answer may be a moment old.
    var isPointerHeld: Bool { get }
    /// The pointer is not shown. Typing does that, and so do games that keep putting it back.
    var isPointerHidden: Bool { get }
    /// Looks again now, which takes longer. Used on arrival, and before going home through
    /// the edge.
    func checkPointerHeld() -> Bool
    var doubleClickInterval: Double { get }
    /// How long a key is held before it repeats, and the time between repeats, in seconds.
    var keyRepeat: (delay: Double, interval: Double) { get }
    /// Where the pointer really is, or nil if unknown.
    var pointerPosition: CGPoint? { get }
    /// What this computer's own mouse and keyboard did since the last call.
    func takeLocalInput() -> LocalInput
    /// Called just before control begins, and after it ends and everything is released.
    func controlChanged(isControlled: Bool)
}

extension InputTargetEnvironment {
    public var pointerPosition: CGPoint? { nil }
    public var isPointerHidden: Bool { false }
    public var keyRepeat: (delay: Double, interval: Double) { (0.5, 0.05) }
    public func takeLocalInput() -> LocalInput { LocalInput() }
    public func controlChanged(isControlled: Bool) {}
}

/// Use of this computer's own mouse and keyboard. It never says which key.
public struct LocalInput: Equatable, Sendable {
    public var movement = 0.0
    public var isPressed = false

    public init(movement: Double = 0, isPressed: Bool = false) {
        self.movement = movement
        self.isPressed = isPressed
    }
}

/// How long messages take to the peer and back, in seconds.
public struct InputRoundTrips: Equatable, Sendable {
    public private(set) var count = 0
    public private(set) var total = 0.0
    public private(set) var longest = 0.0

    mutating func add(_ seconds: Double) {
        count += 1
        total += seconds
        longest = max(longest, seconds)
    }
}

/// Everything marked for tuning in docs/12. Times are in seconds.
public struct InputTargetTuning: Sendable {
    public var arrivalInset: CGFloat = 80
    /// Going home is possible once the pointer is this far from the edge, or after the
    /// delay, so that someone who changes their mind at once is not stuck.
    public var clearDistance: CGFloat = 120
    public var clearDelay = 0.5
    public var pushCounts = 40.0
    public var pushWindow = 0.15
    public var aliveInterval = 0.25
    public var timeout = 1.0
    /// Movement of this computer's own mouse that takes control back.
    public var localCounts = 40.0
    public var localWindow = 0.5
    public var clickDistance: CGFloat = 5
    /// After this long without a move, look where the pointer really is.
    public var pointerCheckDelay = 0.05
    /// Keys stop repeating when the peer has been quiet for this long. Its `alive` comes more
    /// often, so by then the release may be stuck on the way.
    public var repeatSilence = 0.35
    public var curve = PointerCurve()

    public init() {}
}

public enum InputTargetError: Error, Equatable, Sendable {
    /// The control number did not rise, or belongs to this side.
    case invalidControlNumber
    /// A message that only this side may send.
    case unexpectedMessage
}

/// Lets a peer control this computer's pointer and keyboard: decides what to inject, when control ends,
/// and what has to be released. It has no thread, clock or connection of its own. Use it
/// from one thread and pass the time from one monotonic clock.
///
/// Each call returns the messages to send, in order. After an error, or when the connection
/// ends, call `stop()`.
public final class InputTarget {
    private struct Control {
        let number: UInt32
        var totals = InputTotals()
        var position: CGPoint
        let began: Double
        var lastReceived: Double
        var lastAlive: Double
        var lastMove: Double
        var mayGoHome = false
        var held: [InputButton] = []
        var keys: [HeldKey] = []
        var repeating: Repeat?
        var push = Push()
        var pushedExit: DeskEdgePart?
        var localMovement = Push()
        var lastClick: Click?
    }

    private struct HeldKey {
        let usagePage: UInt32
        let usage: UInt32
        let key: MacKey
    }

    private struct Repeat {
        let key: MacKey
        var next: Double
    }

    /// Movement added up over a short window.
    private struct Push {
        private var samples: [(time: Double, counts: Double)] = []

        mutating func add(_ counts: Double, at now: Double, window: Double) -> Double {
            samples.append((now, counts))
            samples.removeAll { now - $0.time > window }
            return samples.reduce(0) { $0 + $1.counts }
        }

        mutating func reset() { samples.removeAll() }
    }

    private struct Click {
        let button: InputButton
        let time: Double
        let position: CGPoint
        let count: Int
    }

    private let injector: InputInjector
    private let environment: InputTargetEnvironment
    private let isControlAllowed: () -> Bool
    private let tuning: InputTargetTuning
    /// 1 when the peer is the client, whose control numbers are odd.
    private let peerParity: UInt32
    private var lastControl: UInt32 = 0
    private var control: Control?

    /// `isControlAllowed` is the owner's permission for this peer, asked for every event.
    public init(
        injector: InputInjector, environment: InputTargetEnvironment, peerIsClient: Bool,
        tuning: InputTargetTuning = .init(), isControlAllowed: @escaping () -> Bool
    ) {
        self.isControlAllowed = isControlAllowed
        self.injector = injector
        self.environment = environment
        self.tuning = tuning
        peerParity = peerIsClient ? 1 : 0
    }

    /// The parts of this computer's edges that lead away from it. The peer decides them, and
    /// until it has, no edge gives control back.
    public var exits: [DeskEdgePart] = []

    public var isControlled: Bool { control != nil }
    /// For the current period of control, or the last one.
    public private(set) var roundTrips = InputRoundTrips()
    /// Whether an app held the pointer at any time during the latest control.
    public private(set) var wasPointerHeld = false

    public func receive(_ message: InputMessage, at now: Double) throws -> [InputMessage] {
        // Check the time first: a message that arrives too late must not revive control.
        var replies = tick(at: now)
        if case .enter(let edge, let monitor, let position) = message.event {
            return replies + (try enter(
                message.control, through: edge, of: monitor, position: position, at: now))
        }
        switch message.event {
        case .accept, .refuse: throw InputTargetError.unexpectedMessage
        default: break
        }
        guard control?.number == message.control else { return replies }
        control?.lastReceived = now
        switch message.event {
        case .move(let totals):
            replies += move(to: totals, at: now, mayGoHome: true)
        case .button(let button, let isDown, let totals):
            _ = move(to: totals, at: now, mayGoHome: false)
            press(button, isDown: isDown, at: now)
        case .wheel(let vertical, let horizontal, _, let totals):
            _ = move(to: totals, at: now, mayGoHome: false)
            if let position = control?.position {
                injector.scroll(vertical: vertical, horizontal: horizontal, at: position)
            }
        case .leave:
            stop()
        case .alive(let microseconds):
            replies.append(
                InputMessage(
                    control: message.control, event: .aliveReply(microseconds: microseconds)))
        case .aliveReply(let microseconds):
            let taken = now - Double(microseconds) / 1_000_000
            if taken >= 0, taken < 60 { roundTrips.add(taken) }
        case .key(let usagePage, let usage, let isDown):
            press(usagePage: usagePage, usage: usage, isDown: isDown, at: now)
        case .enter, .accept, .refuse:
            break
        }
        return replies
    }

    /// Call at least every 50 ms during control. It keeps the connection alive and ends
    /// control when the peer goes quiet, permission is withdrawn or the computer switches user.
    public func tick(at now: Double) -> [InputMessage] {
        guard let current = control else { return [] }
        if now - current.lastReceived >= tuning.timeout {
            stop()
            return []
        }
        if !isControlAllowed() { return end(.permission) }
        if environment.isSwitchedOut { return end(.locked) }
        let local = environment.takeLocalInput()
        if local.isPressed { return localKeyOrButtonPressed() }
        if local.movement > 0 {
            let ending = localMouseMoved(x: local.movement, y: 0, at: now)
            if !ending.isEmpty { return ending }
        }
        guard let layout = environment.layout else { return end(.ending) }
        control?.position = layout.nearestPoint(to: current.position)
        repeatKey(at: now)
        guard now - current.lastAlive >= tuning.aliveInterval else { return [] }
        control?.lastAlive = now
        let microseconds = UInt64(max(now, 0) * 1_000_000)
        return [InputMessage(control: current.number, event: .alive(microseconds: microseconds))]
    }

    /// Releases everything held and ends control, telling the peer why.
    public func end(_ reason: InputLeaveReason) -> [InputMessage] {
        guard let number = control?.number else { return [] }
        stop()
        return [InputMessage(control: number, event: .leave(reason))]
    }

    /// Releases everything held and ends control without a message.
    public func stop() {
        guard let ended = control else { return }
        control = nil
        for button in ended.held.reversed() {
            injector.button(button, isDown: false, at: ended.position, clickCount: 1)
        }
        for held in ended.keys.reversed() {
            injector.key(held.key, isDown: false, isRepeat: false)
        }
        environment.controlChanged(isControlled: false)
    }

    /// Someone moved this computer's own mouse. A bumped desk is not enough to take over.
    public func localMouseMoved(x: Double, y: Double, at now: Double) -> [InputMessage] {
        let moved =
            control?.localMovement.add(hypot(x, y), at: now, window: tuning.localWindow) ?? 0
        return moved >= tuning.localCounts ? end(.localInput) : []
    }

    /// Someone used a key or button of this computer.
    public func localKeyOrButtonPressed() -> [InputMessage] { end(.localInput) }

    /// An app put the pointer somewhere, as games do when they centre it. That is not the
    /// user's movement, so it never counts toward going home.
    public func pointerWasPlaced(at position: CGPoint) {
        guard let layout = environment.layout else { return }
        control?.position = layout.nearestPoint(to: position)
        control?.push.reset()
    }

    private func enter(
        _ number: UInt32, through edge: InputEdge, of monitor: UInt32, position: UInt16,
        at now: Double
    ) throws -> [InputMessage] {
        guard number > lastControl, number % 2 == peerParity else {
            throw InputTargetError.invalidControlNumber
        }
        lastControl = number
        // The peer starts again only when it no longer has the earlier control.
        stop()
        func refuse(_ reason: InputRefusal) -> [InputMessage] {
            [InputMessage(control: number, event: .refuse(reason))]
        }
        guard isControlAllowed() else { return refuse(.permission) }
        guard !environment.isSwitchedOut else { return refuse(.locked) }
        guard let layout = environment.layout else { return refuse(.unavailable) }
        roundTrips = InputRoundTrips()
        environment.controlChanged(isControlled: true)
        // An app that holds the pointer would lose it if it were moved to the edge.
        let isHeld = environment.checkPointerHeld()
        wasPointerHeld = isHeld
        let held = isHeld ? environment.pointerPosition : nil
        let arrival = held.map(layout.nearestPoint) ?? layout.arrival(
            on: monitor, through: edge, position: position, inset: tuning.arrivalInset)
        control = Control(
            number: number, position: arrival, began: now, lastReceived: now, lastAlive: now,
            lastMove: now)
        if held == nil { injector.move(to: arrival, countsX: 0, countsY: 0, held: nil) }
        return [InputMessage(control: number, event: .accept)]
    }

    private func move(
        to totals: InputTotals, at now: Double, mayGoHome: Bool
    ) -> [InputMessage] {
        let isHeld = environment.isPointerHeld
        if isHeld { wasPointerHeld = true }
        findPointer(isHeld: isHeld, at: now)
        guard var current = control, let layout = environment.layout else { return [] }
        let countsX = totals.x &- current.totals.x
        let countsY = totals.y &- current.totals.y
        guard countsX != 0 || countsY != 0 else { return [] }
        let counts = CGVector(dx: Double(countsX), dy: Double(countsY))
        let before = current.position
        current.totals = totals
        if !isHeld {
            current.position = layout.moving(
                current.position,
                by: tuning.curve.points(counts: counts, interval: now - current.lastMove))
        }
        current.lastMove = now
        injector.move(
            to: current.position, countsX: countsX, countsY: countsY, held: current.held.first)

        let position = current.position
        if now - current.began >= tuning.clearDelay
            || exits.allSatisfy({
                layout.distance(from: position, to: $0).map { $0 >= tuning.clearDistance } ?? true
            })
        {
            current.mayGoHome = true
        }
        // Only movement made while already at the edge is a push. The movement that got the
        // pointer there does not count, so a fast flick stops at the edge.
        // In a corner of two exits, the way the mouse mostly moves decides.
        var pushed = 0.0
        var exit: DeskEdgePart?
        if mayGoHome, current.mayGoHome, !isHeld, current.held.isEmpty {
            exit = exits.filter {
                $0.outward(counts) > 0 && layout.isAt($0, before) && layout.isAt($0, position)
            }.max { $0.outward(counts) < $1.outward(counts) }
        }
        if exit != current.pushedExit { current.push.reset() }
        current.pushedExit = exit
        if let exit {
            pushed = current.push.add(exit.outward(counts), at: now, window: tuning.pushWindow)
        }
        guard let exit, pushed >= tuning.pushCounts else {
            control = current
            return []
        }
        // An app may have taken the pointer since the last look.
        if environment.checkPointerHeld() {
            wasPointerHeld = true
            current.push.reset()
            control = current
            return []
        }
        control = current
        return end(.edge(
            exit.edge, monitor: exit.monitor,
            position: layout.position(of: current.position, along: exit)))
    }

    /// An app that holds the pointer keeps it in place, but macOS would still move it to any
    /// position sent, perhaps out of the app's window. So send the place where it is.
    /// A hidden one may be put back all the time, which must not add up to a push at an edge.
    /// Otherwise look only after a pause, when an app may have put it somewhere else.
    private func findPointer(isHeld: Bool, at now: Double) {
        guard let current = control,
            isHeld || environment.isPointerHidden || now - current.lastMove > tuning.pointerCheckDelay,
            let actual = environment.pointerPosition,
            hypot(actual.x - current.position.x, actual.y - current.position.y) > 2
        else { return }
        pointerWasPlaced(at: actual)
    }

    private func press(usagePage: UInt32, usage: UInt32, isDown: Bool, at now: Double) {
        guard var current = control else { return }
        let index = current.keys.firstIndex { $0.usagePage == usagePage && $0.usage == usage }
        let key: MacKey
        if isDown {
            guard index == nil,
                let pressed = MacKey(usagePage: usagePage, usage: usage)
            else { return }
            key = pressed
            current.keys.append(HeldKey(usagePage: usagePage, usage: usage, key: key))
            if key.isRepeating {
                current.repeating = Repeat(key: key, next: now + environment.keyRepeat.delay)
            }
        } else {
            guard let index else { return }
            key = current.keys.remove(at: index).key
            if current.repeating?.key == key { current.repeating = nil }
        }
        control = current
        injector.key(key, isDown: isDown, isRepeat: false)
    }

    /// Repeats only the key pressed last, as a keyboard does.
    private func repeatKey(at now: Double) {
        guard var current = control, var repeating = current.repeating, now >= repeating.next
        else { return }
        let isQuiet = now - current.lastReceived >= tuning.repeatSilence
        // Keep the average rate, but never make up for a longer gap with a burst.
        let interval = max(environment.keyRepeat.interval, 0.01)
        repeating.next = max(repeating.next + interval, now - interval)
        current.repeating = repeating
        control = current
        if !isQuiet { injector.key(repeating.key, isDown: true, isRepeat: true) }
    }

    private func press(_ button: InputButton, isDown: Bool, at now: Double) {
        guard var current = control, current.held.contains(button) != isDown else { return }
        if isDown {
            var count = 1
            if let last = current.lastClick, last.button == button,
                now - last.time <= environment.doubleClickInterval,
                hypot(
                    last.position.x - current.position.x, last.position.y - current.position.y)
                    <= tuning.clickDistance
            {
                count = last.count + 1
            }
            current.lastClick = Click(
                button: button, time: now, position: current.position, count: count)
            current.held.append(button)
        } else {
            current.held.removeAll { $0 == button }
        }
        control = current
        let count = current.lastClick.map { $0.button == button ? $0.count : 1 } ?? 1
        injector.button(button, isDown: isDown, at: current.position, clickCount: count)
    }
}
