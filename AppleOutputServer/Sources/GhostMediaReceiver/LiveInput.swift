import Foundation
import GhostMediaAppleCore
import GhostMediaInput
import GhostMediaProtocolBridge
import os

/// What is known about where the paired client stands. It is kept while the client is away.
public struct SavedDesk: Codable, Equatable, Sendable {
    /// Nil until a user arranged them.
    public var place: DeskPlace?
    /// The client's monitors when it was last here.
    public var monitors: [DeskMonitor]

    public init(place: DeskPlace? = nil, monitors: [DeskMonitor] = []) {
        (self.place, self.monitors) = (place, monitors)
    }
}

/// Lets one client control this Mac's pointer over the input connection: it applies the
/// owner's permission, matches connections to the stream that was started, and makes sure
/// that everything held is released. Safe to call from any thread.
///
/// The injector and the environment are used by one connection thread at a time.
public final class LiveInput: @unchecked Sendable {
    /// How long one wait for the client lasts, and so how soon a change takes effect.
    private static let pollMilliseconds: UInt32 = 20

    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")

    /// One accepted connection.
    private final class Run {}

    private let injector: any InputInjector
    private let environment: any InputTargetEnvironment
    private let source: MacInputSource?
    private let hasAccess: @Sendable () -> Bool
    /// Held while a connection may inject, so that a new one waits for the old to release.
    private let injecting = NSLock()
    private let lock = NSLock()

    // Guarded by lock.
    private var permitted = false
    private var controlling = false
    private var ticket: StreamTicket?  // Nil unless started.
    private var run: Run?
    private var onChange: @Sendable () -> Void = {}
    private var link: DeskLink
    private var isLinked = false
    private var unsent: [DeskEvent] = []  // In order, for the connection's thread to send.
    private var saveDesk: @Sendable (SavedDesk) -> Void = { _ in }

    /// Off in tests, which must not watch the real mouse. Set it before a connection.
    var isTapping = true

    /// `source` lets this Mac's own mouse and keyboard control the client, if the client allows it.
    /// `requestAccess` asks macOS for what the injector needs, and says whether it is there.
    public init(
        injector: any InputInjector, environment: any InputTargetEnvironment,
        source: MacInputSource? = nil,
        requestAccess: @escaping @Sendable () -> Bool = { true }
    ) {
        hasAccess = requestAccess
        link = DeskLink(own: environment.monitors, saved: nil, isClient: false)
        self.injector = injector
        self.environment = environment
        self.source = source
    }

    public var status: ControlStatus {
        lock.withLock { ControlStatus(isAllowed: permitted, isControlling: controlling) }
    }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    func requestAccess() -> Bool { hasAccess() }

    // MARK: - The desk

    /// Call before the client can connect. `save` runs on any thread, whenever it changes.
    public func setDesk(_ desk: SavedDesk, save: @escaping @Sendable (SavedDesk) -> Void) {
        let monitors = environment.monitors
        // What was saved may be damaged. Then start again without it.
        let isUsable = (try? Desk.validate(desk.monitors)) != nil
        lock.withLock {
            guard !isLinked else { return }
            link = DeskLink(
                own: monitors, other: isUsable ? desk.monitors : [], saved: desk.place,
                isClient: false)
            saveDesk = save
        }
        notify()
    }

    /// Nil until the client has been here once.
    public var desk: Desk? { lock.withLock { link.desk } }

    /// The client's own list has arrived over the present connection.
    public var isClientHere: Bool { lock.withLock { isLinked && link.isInStep } }

    /// The user let go of the client there, in the coordinates of `Desk.layout`.
    public func moveClient(x: Int32, y: Int32) {
        changeDesk { $0.drop(x: x, y: y) }
    }

    /// Changes the desk, queues what the client has to be told, and saves what is new.
    private func changeDesk<Failure: Error>(
        _ body: (inout DeskLink) throws(Failure) -> [DeskEvent]
    ) throws(Failure) {
        lock.lock()
        let before = (link.saved, link.other, link.own)
        let events: [DeskEvent]
        do { events = try body(&link) } catch {
            lock.unlock()
            throw error
        }
        if isLinked { unsent += events }
        let saved = SavedDesk(place: link.saved, monitors: link.other)
        let isNew = (before.0, before.1) != (link.saved, link.other)
        let isChange = isNew || before.2 != link.own
        let save = saveDesk
        lock.unlock()
        if isNew { save(saved) }
        if isChange { notify() }
    }

    /// Withdrawing it ends control but keeps the connection, which may also carry control
    /// the other way.
    public func setPermitted(_ isPermitted: Bool) {
        lock.withLock { permitted = isPermitted }
        notify()
    }

    /// Begins the stream, or begins it again, and returns the token that its connection must
    /// present. Any earlier token and connection end.
    func start(sessionID: Data, streamID: UInt32) -> Data {
        let created = StreamTicket(sessionID: sessionID, streamID: streamID)
        lock.withLock { (ticket, run) = (created, nil) }
        return created.token
    }

    /// Ends the stream and its connection, and waits a moment for everything held to be
    /// released, because the app may be about to quit.
    func stop() {
        lock.withLock { (ticket, run) = (nil, nil) }
        if injecting.lock(before: Date(timeIntervalSinceNow: 0.5)) { injecting.unlock() }
    }

    /// Serves one connection until it ends. A wrong attach returns at once. Dropping the
    /// connection closes it.
    func attach(_ connection: SecureConnection) {
        let mine = Run()
        guard let bytes = try? connection.read(count: ProtocolCore.inputAttachLength),
              let attach = try? ProtocolCore.parseInputAttach(bytes),
              (try? connection.setLowLatency()) != nil,
              lock.withLock({ () -> Bool in
                  guard ticket?.use(
                      sessionID: attach.sessionID, streamID: attach.streamID, token: attach.token
                  ) ?? false else { return false }
                  run = mine
                  return true
              })
        else { return }
        injecting.withLock { serve(connection, as: mine) }
        lock.withLock { if run === mine { run = nil } }
    }

    private func serve(_ connection: SecureConnection, as mine: Run) {
        let target = InputTarget(
            injector: injector, environment: environment, peerIsClient: true,
            isControlAllowed: { [self] in lock.withLock { permitted } })
        var codec = InputMessageCodec()
        var slowest = 0.0
        var monitorsReadAt = Self.now
        let monitors = environment.monitors
        lock.withLock {
            _ = link.monitorsChanged(to: monitors)
            unsent = link.begin()
            isLinked = true
        }
        source?.connect(tapping: isTapping)
        source?.setDesk(desk)
        func sendDesk() throws {
            let events = lock.withLock { () -> [DeskEvent] in
                defer { unsent = [] }
                return unsent
            }
            for event in events { try connection.tls.sendAll(codec.encode(event)) }
        }
        func send(_ messages: [InputMessage]) throws {
            for message in messages {
                try connection.tls.sendAll(codec.encode(message))
                // Only why control began and ended, never what was done with it.
                switch message.event {
                case .accept: Self.log.notice("control began")
                case .refuse(let reason):
                    Self.log.notice("control refused: \(String(describing: reason), privacy: .public)")
                case .leave(let reason):
                    let why = if case .edge = reason { "edge" } else { String(describing: reason) }
                    Self.log.notice("control given back: \(why, privacy: .public)")
                default: break
                }
            }
        }
        defer {
            // Release first: telling the client may fail or take time.
            let goodbye = target.end(.ending) + (source?.disconnect() ?? [])
            if setControlling(false) { Self.logEnd(target.roundTrips, wasPointerHeld: target.wasPointerHeld, slowest: slowest) }
            try? send(goodbye)
            lock.withLock {
                link.end()
                (isLinked, unsent) = (false, [])
            }
        }
        do {
            while lock.withLock({ run === mine }) {
                try sendDesk()
                while let bytes = connection.take(count: InputMessageCodec.messageBytes) {
                    if InputMessageCodec.isDeskMessage(bytes) {
                        let event = try codec.decodeDesk(bytes)
                        try changeDesk { try $0.receive(event) }
                        target.exits = lock.withLock { link.exits }
                        source?.setDesk(desk)
                        continue
                    }
                    let message = try codec.decode(bytes)
                    // The client's numbers are odd, and ours are even.
                    if message.control % 2 == 0, let source {
                        try source.receive(message)
                        continue
                    }
                    if case .enter = message.event, let source, !source.yieldToClient() {
                        try send([InputMessage(control: message.control, event: .refuse(.busy))])
                        continue
                    }
                    let began = Self.now
                    if case .enter = message.event { slowest = 0 }
                    let replies = try target.receive(message, at: began)
                    slowest = max(slowest, Self.now - began)
                    try send(replies)
                }
                try send(target.tick(at: Self.now))
                if Self.now - monitorsReadAt >= 1 {
                    monitorsReadAt = Self.now
                    let monitors = environment.monitors
                    changeDesk { $0.monitorsChanged(to: monitors) }
                    source?.setDesk(desk)  // The user may have moved the client too.
                }
                if setControlling(target.isControlled), !target.isControlled {
                    Self.logEnd(target.roundTrips, wasPointerHeld: target.wasPointerHeld, slowest: slowest)
                }
                if let source {
                    source.setControlled(target.isControlled)
                    for message in source.takeMessages() {
                        try connection.tls.sendAll(codec.encode(message))
                    }
                    for event in source.takeEvents() { Self.log(event) }
                }
                try connection.receive(
                    waitingUpTo: source?.isActive ?? false ? 1 : Self.pollMilliseconds)
            }
        } catch {
            // Lost or wrong; the client starts the stream again.
        }
    }

    private static var now: Double {
        Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000_000
    }

    private static func log(_ event: MacInputSource.Event) {
        switch event {
        case .began: log.notice("this Mac controls the client")
        case .ended(let reason, let drifts):
            let why = if case .edge = reason { "edge" } else { String(describing: reason) }
            log.notice("this Mac's mouse is back: \(why, privacy: .public); pointer put back \(drifts) times")
        case .refused(let reason):
            log.notice("the client refused: \(String(describing: reason), privacy: .public)")
        case .noAnswer: log.notice("the client did not answer in time")
        case .blocked(let why): log.notice("the pointer stays on this Mac: \(why, privacy: .public)")
        }
    }

    private static func logEnd(_ trips: InputRoundTrips, wasPointerHeld: Bool, slowest: Double) {
        let average = trips.count == 0 ? 0 : trips.total / Double(trips.count) * 1_000
        log.notice("""
            control ended; there and back \(average, format: .fixed(precision: 1)) ms on average, \
            \(trips.longest * 1_000, format: .fixed(precision: 1)) ms at most, \(trips.count) times; \
            an app held the pointer: \(wasPointerHeld ? "yes" : "no", privacy: .public); \
            slowest step \(slowest * 1_000, format: .fixed(precision: 1)) ms
            """)
    }

    /// Returns whether this is a change.
    private func setControlling(_ isControlling: Bool) -> Bool {
        let isChange = lock.withLock { () -> Bool in
            defer { controlling = isControlling }
            return controlling != isControlling
        }
        if isChange { notify() }
        return isChange
    }

    private func notify() { lock.withLock { onChange }() }
}
