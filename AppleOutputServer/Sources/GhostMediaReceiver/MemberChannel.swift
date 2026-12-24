import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge

/// What a session asks of its owner. All calls come from `work`.
protocol MemberHandler: AnyObject {
    /// Both ends know each other and the UDP ports. Streams may still have to wait until both
    /// have the same configuration.
    func isReady()
    /// `device.list` or something about a stream. Each needs one answer, in order.
    func received(request: MemberMessage) throws
    /// `event.device.changed` or `event.stream.stopped`.
    func received(event: MemberMessage)
    /// A new configuration has ended these streams. The other end is told.
    func ended(_ streams: [MemberSession.Stream])
    func groupChanged()
}

/// The control connection between two members, docs/14, for either end: the hello, liveness, and
/// the configuration, which it keeps the same on both ends. One thread owns it.
final class MemberChannel {
    typealias Answer = (MemberMessage) throws -> Void

    struct Failure: Error, Equatable, CustomStringConvertible {
        let description: String
        init(_ description: String) { self.description = description }
    }

    struct Configuration {
        var ownKey: Data
        var peerKey: Data
        var isOpener: Bool
        var bootID: UUID
        var udpPort: UInt16
        /// For a hub: adds a computer to the group if the user has just approved it.
        var admit: ((Data) throws -> Bool)?
        var pingInterval = Duration.seconds(2)
        var silence = Duration.seconds(6)
        var helloDeadline = Duration.seconds(2)
        var groupDeadline = Duration.seconds(10)
    }

    let connection: SecureConnection
    let configuration: Configuration
    /// As applied to this session.
    private(set) var group: SignedGroup?
    private(set) var sessionID: Data
    private(set) var peerBootID: UUID?
    private(set) var peerUDPPort: UInt16 = 0
    private(set) var isReady = false
    /// The other end's, or ours.
    private(set) var endReason = ""

    private let groups: GroupHolder
    private weak var handler: (any MemberHandler)?
    private var session: MemberSession
    private var decoder = ControlFrameDecoder()
    private var bytes = [UInt8](repeating: 0, count: 4_096)
    private var queue: [(message: MemberMessage, answer: Answer?)] = []
    private var waiting: [(message: MemberMessage, answer: Answer?)] = []  // Sent, oldest first.

    private var reader: GroupReader?
    private var readTerm: UInt32 = 0
    /// Earlier terms than this were already asked for.
    private var nextTerm: UInt32 = 0
    private var fetchAgain = ContinuousClock.now
    private var behindSince: ContinuousClock.Instant?

    private var hasEnded = false
    private var isClosing = false
    private let began = ContinuousClock.now
    private var lastHeard = ContinuousClock.now
    private var nextPing = ContinuousClock.now
    private var pings: UInt64 = 0

    init(
        _ connection: SecureConnection, configuration: Configuration, groups: GroupHolder,
        handler: any MemberHandler
    ) throws {
        (self.connection, self.configuration, self.groups, self.handler) = (connection, configuration, groups, handler)
        let group = groups.current
        self.group = group
        session = try MemberSession(
            isOpener: configuration.isOpener, ownKey: configuration.ownKey, peerKey: configuration.peerKey,
            group: group?.version)
        sessionID = Data((0..<16).map { _ in UInt8.random(in: .min ... .max) })
        // An answer followed by a request must not wait for an acknowledgement.
        try connection.setLowLatency()
        decoder.append(connection.take(count: connection.received.count) ?? Data())
        if configuration.isOpener { try greet() }
    }

    var isOpener: Bool { configuration.isOpener }
    /// Both ends have the same configuration, so streams may be opened and started.
    var isInStep: Bool { session.isInStep }
    var problem: MemberSession.Problem { session.problem }
    var streams: [MemberSession.Stream] { session.streams }
    func stream(_ id: UInt32) -> MemberSession.Stream? { session.stream(id) }

    /// Sends what may be sent, and waits up to this long for messages. Returns false once the
    /// session has been closed in good order, and throws if it failed.
    func work(waitingUpTo milliseconds: UInt32) throws -> Bool {
        guard !hasEnded else { return false }
        try followGroup()
        fetchGroup()
        try keepAlive()
        try sendQueued()
        // The first look may wait. Whatever else has arrived is then taken at once.
        var wait = milliseconds
        while !hasEnded, try receive(waitingUpTo: wait) {
            try sendQueued()
            wait = 0
        }
        try checkDeadlines()
        return !hasEnded
    }

    // MARK: For the owner

    /// Queues a request. If it cannot be made at all, `answer` gets an error at once.
    var peerKey: Data { configuration.peerKey }

    func request(_ message: MemberMessage, answer: Answer? = nil) {
        // A ping must not wait behind a stream that takes long to open.
        queue.insert((message, answer), at: message.kind == .ping ? 0 : queue.count)
    }

    /// Answers the oldest request that the handler has got. `prepare` runs just before the
    /// answer leaves and gets the number of the stream, which an open has only then: the other
    /// end may use the stream as soon as it has the answer.
    func answer(_ result: MemberMessage, prepare: (UInt32) throws -> Void = { _ in }) throws {
        guard !hasEnded, session.phase != .closed else { return }
        do {
            try send(result, prepare: prepare)
        } catch MemberSession.SendError.noRoute {
            // The route or the stream went away while the handler was busy.
            try refuse(result.kind == .streamOpen ? "FORBIDDEN" : "NOT_FOUND")
        }
    }

    func refuse(_ code: String, isRetryable: Bool = false, text: String = "") throws {
        guard !hasEnded, session.phase != .closed else { return }
        try send(.error(code, isRetryable: isRetryable, text: text))
    }

    /// Tells the other end, if the rules still allow it.
    func tell(_ event: MemberMessage) throws {
        guard !hasEnded else { return }
        do { try send(event) } catch is MemberSession.SendError {}
    }

    /// `work` then goes on until the other end has answered. Nobody hears the answers to earlier
    /// requests any more, because whoever asked may be gone.
    func close(reason: String = "") throws {
        guard !hasEnded, !isClosing else { return }
        isClosing = true
        if endReason.isEmpty { endReason = reason }
        queue = []
        waiting = waiting.map { ($0.message, nil) }
        var message = MemberMessage.request(.sessionClose)
        try message.setReason(reason)
        do {
            try send(message)
            waiting.append((message, nil))
        } catch is MemberSession.SendError {
            hasEnded = true
        }
    }

    // MARK: Messages

    private func greet() throws {
        var hello = MemberMessage.request(.sessionHello)
        (hello.bootID, hello.udpPort) = (configuration.bootID, UInt32(configuration.udpPort))
        try hello.setGroup(group?.version)
        request(hello) { [unowned self] answer in
            guard answer.form == .result else { return }  // The session is closed.
            (peerBootID, sessionID) = (answer.bootID, answer.sessionID)
            var bind = MemberMessage.request(.transportBind)
            bind.udpPort = UInt32(configuration.udpPort)
            try bind.setSessionID(sessionID)
            request(bind) { [unowned self] bound in
                guard bound.form == .result else { return }
                becomeReady(peerUDPPort: bound.udpPort)
            }
        }
    }

    private func becomeReady(peerUDPPort port: UInt32) {
        peerUDPPort = UInt16(clamping: port)
        isReady = true
        handler?.isReady()
    }

    private func sendQueued() throws {
        while let next = queue.first, !hasEnded, session.phase != .closed {
            let overtakes = next.message.kind == .ping || next.message.kind == .sessionClose
            let isBusy = waiting.contains { $0.message.kind != .ping }
            guard waiting.count < 4, overtakes || !isBusy else { return }
            do {
                try send(next.message)
                queue.removeFirst()
                waiting.append(next)
            } catch let error as MemberSession.SendError {
                let isOpen = next.message.kind == .streamOpen
                if error == .tooSoon, !isOpen { return }  // It goes out later.
                queue.removeFirst()
                let needsStep = isOpen || next.message.kind == .streamStart || next.message.kind == .deviceList
                let refusal =
                    switch error {
                    case .noRoute: try MemberMessage.error("FORBIDDEN")
                    case .tooSoon: try MemberMessage.error("LIMIT_EXCEEDED", isRetryable: true)
                    case .notNow: try MemberMessage.error("STATE_CONFLICT", isRetryable: needsStep && !isInStep)
                    }
                try next.answer?(refusal)
            }
        }
    }

    private func send(_ message: MemberMessage, prepare: (UInt32) throws -> Void = { _ in }) throws {
        var message = message
        let json = try session.send(&message, group: group?.configuration, nowNanoseconds: Self.now)
        try prepare(message.streamID)
        try connection.tls.sendAll(ProtocolCore.encodeControlFrame(json))
    }

    /// Whether something arrived.
    private func receive(waitingUpTo milliseconds: UInt32) throws -> Bool {
        if let json = try decoder.nextPayload() {
            try received(json)
            return true
        }
        let count: Int
        do {
            count = try connection.tls.receive(into: &bytes, waitingUpTo: milliseconds)
        } catch {
            guard isClosing else { throw error }
            hasEnded = true  // The other end may close the connection instead of answering.
            return false
        }
        guard count > 0 else { return false }
        lastHeard = .now
        decoder.append(Data(bytes.prefix(count)))
        return true
    }

    private func received(_ json: Data) throws {
        switch try session.receive(json, group: group?.configuration, nowNanoseconds: Self.now) {
        case .refuse(let answer):
            // The rules have settled this request, so the answer does not pass them again.
            try connection.tls.sendAll(ProtocolCore.encodeControlFrame(answer.encoded()))
        case .close(let problem):
            guard problem == .none else { throw fail(Self.describe(problem)) }
            hasEnded = true  // The answer to our own session.close.
        case .ignore(let message):
            // Whoever asked still has to learn that the answer came.
            if message.form != .event { try waiting.removeFirst().answer?(message) }
        case .act(let message):
            switch message.form {
            case .result, .error: try waiting.removeFirst().answer?(message)
            case .request: try received(request: message)
            case .event where message.kind == .groupChanged: (fetchAgain, nextTerm) = (.now, 0)
            case .event: handler?.received(event: message)
            case nil: break
            }
        }
    }

    private func received(request message: MemberMessage) throws {
        switch message.kind {
        case .sessionHello:
            if message.group == nil {
                guard try configuration.admit?(configuration.peerKey) == true else {
                    try refuse("FORBIDDEN")
                    throw fail("a computer that nobody has approved wants to join")
                }
            }
            try followGroup()  // It may have just been added.
            peerBootID = message.bootID
            var result = MemberMessage.result(.sessionHello)
            (result.bootID, result.udpPort) = (configuration.bootID, UInt32(configuration.udpPort))
            try result.setSessionID(sessionID)
            try result.setGroup(group?.version)
            try answer(result)
            if session.phase == .closed { throw fail(Self.describe(session.problem)) }
        case .transportBind:
            guard message.sessionID == sessionID else {
                try refuse("STATE_CONFLICT")
                throw fail("the other computer bound another session")
            }
            var result = MemberMessage.result(.transportBind)
            result.udpPort = UInt32(configuration.udpPort)
            try answer(result)
            becomeReady(peerUDPPort: message.udpPort)
        case .ping:
            var result = MemberMessage.result(.ping)
            try result.setPingToken(message.pingToken)
            result.monotonicNanoseconds = Self.now
            try answer(result)
        case .groupRead:
            guard
                let found = try groups.find(term: message.readTerm, revision: message.readRevision),
                let block = try MemberMessage.groupBlock(
                    of: found.bytes, signature: found.signature, revision: found.version.revision,
                    offset: message.readOffset)
            else { return try refuse("NOT_FOUND") }
            try answer(block)
        case .sessionClose:
            endReason = message.reason
            // The other end may have gone already.
            try? answer(.result(.sessionClose))
            hasEnded = true
        default:
            guard let handler else { return try refuse("DEVICE_UNAVAILABLE", isRetryable: true) }
            try handler.received(request: message)
        }
    }

    // MARK: Liveness

    private func keepAlive() throws {
        guard isOpener, isReady, !isClosing, .now >= nextPing else { return }
        nextPing = .now + configuration.pingInterval
        pings += 1
        let token = "ping-\(pings)"
        var ping = MemberMessage.request(.ping)
        try ping.setPingToken(token)
        request(ping) { [unowned self] answer in
            guard answer.form != .result || answer.pingToken == token else {
                throw fail("the other computer answered a ping with the wrong token")
            }
        }
    }

    private func checkDeadlines() throws {
        guard !hasEnded else { return }
        let now = ContinuousClock.now
        if !isReady, now - began > configuration.helloDeadline {
            throw fail("the other computer did not finish the hello in time")
        }
        if now - lastHeard > configuration.silence { throw fail("the other computer has gone quiet") }
        guard isReady, !isClosing, let theirs = session.peerGroup, group?.version.isOlder(than: theirs) ?? true else {
            behindSince = nil
            return
        }
        if let since = behindSince {
            guard now - since > configuration.groupDeadline else { return }
            behindSince = nil
            try close(reason: GroupRefusal.invalid.rawValue)
        } else {
            behindSince = now
        }
    }

    private func fail(_ why: String) -> Failure {
        endReason = why
        return Failure(why)
    }

    private static var now: UInt64 { DispatchTime.now().uptimeNanoseconds }

    private static func describe(_ problem: MemberSession.Problem) -> String {
        switch problem {
        case .tooManyRequests: "the other computer sent too many requests"
        case .notAMember: "the other computer is not in this group"
        case .otherGroup: "the other computer belongs to another group"
        case .twoVersions: "the two computers have different configurations with the same number"
        case .none, .brokeRules: "the other computer broke the rules of the session"
        }
    }

    // MARK: The configuration

    /// Takes over what another session, or the owner on a hub, has changed.
    private func followGroup() throws {
        if let current = groups.current, current != group { try apply(current) }
    }

    private func apply(_ next: SignedGroup) throws {
        let hasGreeted = session.phase != .hello
        if hasGreeted, !isClosing {
            // The other end should hear why, and nothing can be sent once the rules have ended
            // the session.
            if next.configuration.position(ofPublicKey: configuration.ownKey) == nil {
                try close(reason: GroupRefusal.notAMember.rawValue)
            } else if next.configuration.position(ofPublicKey: configuration.peerKey) == nil {
                try close(reason: "removed")
            }
        }
        let ended = try session.apply(next.configuration)
        (group, nextTerm) = (next, 0)
        if !ended.isEmpty { handler?.ended(ended) }
        guard session.phase != .closed else {
            guard session.problem == .notAMember else { throw fail(Self.describe(session.problem)) }
            hasEnded = true
            return
        }
        guard hasGreeted, !isClosing else { return }
        var changed = MemberMessage.event(.groupChanged)
        try changed.setGroup(next.version)
        try tell(changed)
        for stream in ended {
            var message = stream.isOurs ? MemberMessage.request(.streamClose) : .event(.streamStopped)
            message.streamID = stream.id
            if stream.isOurs {
                request(message)
            } else {
                try message.setReason("no_route")
                try tell(message)
            }
        }
        handler?.groupChanged()
    }

    /// Asks for the next piece of what the other end has and this one lacks: first the last
    /// configuration of each term from ours on, so that every takeover can be checked.
    private func fetchGroup() {
        guard isReady, !isClosing, reader == nil, .now >= fetchAgain, let theirs = session.peerGroup else { return }
        if let own = group?.version, !own.isOlder(than: theirs) { return }
        let term = min(group.map { max(nextTerm, $0.version.term) } ?? theirs.term, theirs.term)
        readTerm = term
        let reader = GroupReader(term: term, revision: term == theirs.term ? theirs.revision : 0)
        self.reader = reader
        request(reader.nextRequest) { [unowned self] in try take($0) }
    }

    private func take(_ answer: MemberMessage) throws {
        guard var reader, !isClosing else { return }
        self.reader = nil
        guard answer.form == .result else {
            // An earlier term may be gone there. The last one may just have been replaced.
            if readTerm < session.peerGroup?.term ?? 0 {
                nextTerm = readTerm + 1
            } else {
                fetchAgain = .now + .seconds(1)
            }
            return
        }
        do {
            guard let whole = try reader.take(answer) else {
                self.reader = reader
                return request(reader.nextRequest) { [unowned self] in try take($0) }
            }
            let next = try SignedGroup(bytes: whole.configuration, signature: whole.signature)
            guard next.version.term == readTerm else { throw GroupRefusal.invalid }
            let isLast = readTerm >= session.peerGroup?.term ?? 0
            do {
                try groups.accept(next, from: configuration.peerKey, ownKey: configuration.ownKey)
            } catch let refusal as GroupRefusal where isLast {
                return try close(reason: refusal.rawValue)
            } catch is GroupRefusal {}  // A later term may explain it.
            try followGroup()
            // After applying it, which starts again from the new term.
            nextTerm = isLast ? 0 : next.version.term + 1
        } catch is GroupRefusal {
            try close(reason: GroupRefusal.invalid.rawValue)
        } catch is ProtocolCoreError {
            try close(reason: GroupRefusal.invalid.rawValue)
        }
    }
}
