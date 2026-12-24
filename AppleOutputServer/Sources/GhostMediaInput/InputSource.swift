import CoreGraphics
import GhostMediaProtocolBridge

/// Everything marked for tuning in docs/12. Times are in seconds.
public struct InputSourceTuning: Sendable {
    public var pushCounts: Int64 = 40
    public var pushWindow = 0.15
    /// After arriving, a crossing is possible once the pointer has been clear of the edge or
    /// this long has passed.
    public var clearDelay = 0.5
    public var answerTimeout = 0.3
    public var aliveInterval = 0.25
    public var timeout = 1.0
    public init() {}
}

/// Where on the other computer the pointer arrives, or where it left it.
public struct InputArrival: Equatable, Sendable {
    public var edge: InputEdge
    public var monitor: UInt32
    public var position: UInt16

    public init(edge: InputEdge, monitor: UInt32, position: UInt16) {
        (self.edge, self.monitor, self.position) = (edge, monitor, position)
    }
}

/// The source's half of docs/12: watches for a push through an edge, asks for control, sends
/// this Mac's mouse and keyboard while it has it, and always gives them back. It has no thread,
/// clock or connection. The rules are the same as in the Windows app.
public struct InputSource {
    /// Where this Mac's pointer is, as seen with each movement.
    public struct Pointer: Equatable, Sendable {
        /// On an edge that leads to the other computer: which one, and where it leads.
        public var exit: (edge: InputEdge, to: InputArrival)?
        /// Well away from any such edge.
        public var isClear: Bool
        /// False while an app holds the pointer or a password is protected.
        public var mayCross: Bool

        public init(
            exit: (edge: InputEdge, to: InputArrival)? = nil, isClear: Bool = false,
            mayCross: Bool = true
        ) {
            (self.exit, self.isClear, self.mayCross) = (exit, isClear, mayCross)
        }
        public static func == (a: Self, b: Self) -> Bool {
            a.exit?.edge == b.exit?.edge && a.exit?.to == b.exit?.to && a.isClear == b.isClear
                && a.mayCross == b.mayCross
        }
    }

    public enum End: Equatable, Sendable {
        /// Where it left the other computer.
        case edge(InputArrival)
        case targetInput, permission, locked, silence, stopped, targetEnded
    }

    /// Something that happened, for `takeNews`.
    public enum News: Equatable, Sendable {
        case began
        case ended(End)
        case refused(InputRefusal)
        case noAnswer
    }

    /// A physical key. Use page 0 and any number for one that the other computer has no name
    /// for: it is hidden too, but not sent.
    public struct Key: Hashable, Sendable {
        public let page, usage: UInt32
        public init(page: UInt32, usage: UInt32) { (self.page, self.usage) = (page, usage) }
    }

    private enum State { case local, asking, controlling }

    private let tuning: InputSourceTuning
    /// This end opened the connection. If both ask for control at once, it gets it.
    public private(set) var isClient: Bool
    private var firstControl: UInt32 { isClient ? 1 : 2 }
    private let send: (InputMessage) -> Void

    private var state = State.local
    private var nextControl: UInt32
    private var control: UInt32 = 0  // The last one asked for; 0 before the first.
    private var isAnswerDue = false  // It was given up before the target answered.
    private var askedAt = 0.0
    private var lastReceived = 0.0
    private var lastAlive = 0.0
    private var totals = InputTotals()

    private var mayCross = true
    private var arrivedAt: Double?
    private var pushes: [(time: Double, counts: Int64)] = []
    private var pushedEdge: InputEdge?
    private var localButtons: Set<InputButton> = []  // Down, and seen by local apps.
    private var takenButtons: Set<InputButton> = []  // Down, but never shown to them.
    private var takenKeys: Set<Key> = []
    private var news: [News] = []

    /// `send` must only queue the message, because it runs inside the event tap.
    public init(
        isClient: Bool, tuning: InputSourceTuning = .init(), send: @escaping (InputMessage) -> Void
    ) {
        self.tuning = tuning
        self.send = send
        self.isClient = isClient
        nextControl = isClient ? 1 : 2
    }

    /// True while the mouse belongs to the other computer, so local apps must not see it.
    public var isControlling: Bool { state == .controlling }
    public var hasLocalButton: Bool { !localButtons.isEmpty }
    /// macOS reported movement without a button, so a release was missed.
    public mutating func forgetLocalButtons() { localButtons = [] }
    public var isAsking: Bool { state == .asking }
    /// Something is down whose release local apps must not see either.
    public var isHolding: Bool { !takenKeys.isEmpty || !takenButtons.isEmpty }
    /// When its release will not be reported.
    public mutating func forgetHeld() { (takenKeys, takenButtons) = ([], []) }

    /// For a new connection, whose control numbers start again. Release the mouse first.
    public mutating func restart(isClient: Bool) {
        self.isClient = isClient
        nextControl = firstControl
        control = 0
        isAnswerDue = false
    }

    public mutating func takeNews() -> [News] {
        defer { news = [] }
        return news
    }

    // MARK: - This Mac's mouse and keyboard

    /// Mouse counts, not pointer movement.
    public mutating func moved(x: Int32, y: Int32, pointer: Pointer, at now: Double) {
        if state == .controlling {
            guard x != 0 || y != 0 else { return }
            totals.x &+= x
            totals.y &+= y
            tell(.move(totals))
            return
        }
        if pointer.isClear || arrivedAt.map({ now - $0 >= tuning.clearDelay }) ?? false {
            mayCross = true
        }
        if pointer.exit?.edge != pushedEdge {
            pushedEdge = pointer.exit?.edge
            pushes = []
        }
        guard state == .local, mayCross, pointer.mayCross, let exit = pointer.exit,
            localButtons.isEmpty, takenButtons.isEmpty
        else {
            pushes = []
            return
        }
        let counts: Int64 =
            switch exit.edge {
            case .left: -Int64(x)
            case .right: Int64(x)
            case .top: -Int64(y)
            case .bottom: Int64(y)
            }
        guard counts >= 0 else {
            pushes = []
            return
        }
        // The movement that got the pointer to the edge is reported with the pointer already
        // on it, so the first one never counts.
        pushes.append((now, pushes.isEmpty ? 0 : counts))
        while pushes.count > 1, now - pushes[0].time > tuning.pushWindow { pushes.removeFirst() }
        if pushes.reduce(0, { $0 + $1.counts }) >= tuning.pushCounts { ask(exit.to, at: now) }
    }

    /// Returns true if local apps must not see it.
    public mutating func button(_ button: InputButton, isDown: Bool, at now: Double) -> Bool {
        if !isDown, localButtons.remove(button) != nil {
            return false  // Local apps saw it go down, so they must see it come up.
        }
        if !isDown, takenButtons.remove(button) != nil {
            if state == .controlling { tell(.button(button, isDown: false, totals)) }
            return true  // Also after control has ended: they never saw it go down.
        }
        guard state == .controlling else {
            if isDown {
                localButtons.insert(button)
                pushes = []
                if state == .asking { giveUpAsking(at: now) }  // The press belongs here.
            }
            return false
        }
        if isDown {
            takenButtons.insert(button)
            tell(.button(button, isDown: true, totals))
        }
        return true
    }

    /// 120 is one notch, away from the user or rightward. Returns true if local apps must not
    /// see it.
    public mutating func wheel(vertical: Int32, horizontal: Int32, isFine: Bool = false) -> Bool {
        guard state == .controlling else { return false }
        var rest = (vertical, horizontal)
        func take(_ rest: inout Int32) -> Int32 {
            let part = min(max(rest, -Self.maximumWheel), Self.maximumWheel)
            rest -= part
            return part
        }
        while rest != (0, 0) {  // Several messages if it is more than one can carry.
            tell(.wheel(
                vertical: take(&rest.0), horizontal: take(&rest.1), isFine: isFine, totals))
        }
        return true
    }
    private static let maximumWheel: Int32 = 12_000  // GM_INPUT_MAX_WHEEL

    /// Returns true if local apps must not see it. Pass repeats too.
    public mutating func key(_ key: Key, isDown: Bool) -> Bool {
        if takenKeys.contains(key) {
            if isDown { return true }  // The other computer makes its own repeats.
            takenKeys.remove(key)
        } else if state != .controlling || !isDown {
            return false
        } else {
            takenKeys.insert(key)
        }
        if state == .controlling, key.page != 0 {
            tell(.key(usagePage: key.page, usage: key.usage, isDown: isDown))
        }
        return true
    }

    // MARK: - The other computer

    /// Throws if it broke the protocol. Then release the mouse and close the connection.
    public mutating func receive(_ message: InputMessage, at now: Double) throws {
        switch message.event {
        case .accept, .refuse, .leave, .alive, .aliveReply: break
        default: throw InputStreamError.malformed  // Only a source may send it.
        }
        guard control != 0, message.control <= control else { throw InputStreamError.malformed }
        tick(at: now)  // A message that arrives too late must not revive control.
        guard message.control == control else { return }
        switch message.event {
        case .accept, .refuse:
            if state == .asking {
                if case .refuse(let reason) = message.event {
                    state = .local
                    news.append(.refused(reason))
                    arrived(at: now)
                } else {
                    state = .controlling
                    totals = InputTotals()
                    (lastReceived, lastAlive) = (now, now)
                    news.append(.began)
                }
            } else if isAnswerDue {
                isAnswerDue = false
                if message.event == .accept { tell(.leave(.tooLate)) }
            } else {
                throw InputStreamError.malformed  // It answered twice.
            }
        case .leave(let reason) where state == .controlling:
            finish(Self.end(reason), at: now)
        case .alive(let microseconds) where state == .controlling:
            lastReceived = now
            tell(.aliveReply(microseconds: microseconds))
        case .aliveReply where state == .controlling:
            lastReceived = now
        default: break
        }
    }

    /// Call at least every 50 ms.
    public mutating func tick(at now: Double) {
        switch state {
        case .asking where now - askedAt >= tuning.answerTimeout:
            news.append(.noAnswer)
            giveUpAsking(at: now)
        case .controlling where now - lastReceived >= tuning.timeout:
            finish(.silence, at: now)
        case .controlling where now - lastAlive >= tuning.aliveInterval:
            lastAlive = now
            tell(.alive(microseconds: UInt64(now * 1_000_000)))
        default: break
        }
    }

    /// Takes the mouse back, whatever the other computer does.
    public mutating func release(_ reason: End, at now: Double) {
        switch state {
        case .local: break
        case .asking: giveUpAsking(at: now)
        case .controlling:
            finish(reason, at: now)  // First, so that a failure to send cannot keep the mouse.
            tell(.leave(reason == .locked ? .locked : .ending))
        }
    }

    /// The other computer asked first, or at the same time. Its late answer is ignored.
    public mutating func yield(at now: Double) { if state == .asking { giveUpAsking(at: now) } }

    private static func end(_ reason: InputLeaveReason) -> End {
        switch reason {
        case .edge(let edge, let monitor, let position):
            .edge(InputArrival(edge: edge, monitor: monitor, position: position))
        case .localInput: .targetInput
        case .permission: .permission
        case .locked: .locked
        case .shortcut, .tooLate, .ending: .targetEnded
        }
    }

    private mutating func ask(_ to: InputArrival, at now: Double) {
        pushes = []
        control = nextControl
        nextControl += 2
        isAnswerDue = false
        askedAt = now
        state = .asking
        tell(.enter(to.edge, monitor: to.monitor, position: to.position))
    }

    private mutating func giveUpAsking(at now: Double) {
        state = .local
        isAnswerDue = true
        arrived(at: now)
    }

    private mutating func finish(_ reason: End, at now: Double) {
        state = .local
        news.append(.ended(reason))
        arrived(at: now)
    }

    private mutating func arrived(at now: Double) {
        mayCross = false
        arrivedAt = now
        pushes = []
    }

    private func tell(_ event: InputEvent) { send(InputMessage(control: control, event: event)) }
}
