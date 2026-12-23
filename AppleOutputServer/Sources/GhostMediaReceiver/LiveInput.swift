import Foundation
import GhostMediaAppleCore
import GhostMediaInput
import GhostMediaProtocolBridge
import os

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

    /// `requestAccess` asks macOS for what the injector needs, and says whether it is there.
    public init(
        injector: any InputInjector, environment: any InputTargetEnvironment,
        requestAccess: @escaping @Sendable () -> Bool = { true }
    ) {
        hasAccess = requestAccess
        self.injector = injector
        self.environment = environment
    }

    public var status: ControlStatus {
        lock.withLock { ControlStatus(isAllowed: permitted, isControlling: controlling) }
    }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    func requestAccess() -> Bool { hasAccess() }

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
            let goodbye = target.end(.ending)
            if setControlling(false) { Self.logEnd(target.roundTrips, wasPointerHeld: target.wasPointerHeld, slowest: slowest) }
            try? send(goodbye)
        }
        do {
            while lock.withLock({ run === mine }) {
                while let bytes = connection.take(count: InputMessageCodec.messageBytes) {
                    let message = try codec.decode(bytes)
                    let began = Self.now
                    if case .enter = message.event { slowest = 0 }
                    let replies = try target.receive(message, at: began)
                    slowest = max(slowest, Self.now - began)
                    try send(replies)
                }
                try send(target.tick(at: Self.now))
                if setControlling(target.isControlled), !target.isControlled {
                    Self.logEnd(target.roundTrips, wasPointerHeld: target.wasPointerHeld, slowest: slowest)
                }
                try connection.receive(waitingUpTo: Self.pollMilliseconds)
            }
        } catch {
            // Lost or wrong; the client starts the stream again.
        }
    }

    private static var now: Double {
        Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000_000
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
