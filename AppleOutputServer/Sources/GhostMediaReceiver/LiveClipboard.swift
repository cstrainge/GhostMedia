import Foundation
import GhostMediaAppleCore
import GhostMediaClipboard
import GhostMediaProtocolBridge
import os

/// Shares this Mac's clipboard with every session that has started it, each over its own
/// connection. `ClipboardGroup` decides whose copy counts. The clipboard is used only on the
/// main thread, and that thread never waits for the network except while an app pastes
/// something that another computer still has. Safe to call from any thread.
public final class LiveClipboard: @unchecked Sendable {
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "clipboard")
    private static let pollMilliseconds: UInt32 = 20
    /// How often to look for a new copy.
    private static let lookInterval = 0.25
    /// A little longer than the link allows a fetch.
    private static let pasteTimeout = 11.0

    private struct Session {
        /// Whose copies these are, for `ClipboardGroup`.
        let owner: Data
        var ticket: StreamTicket
        var run: Run?
    }

    /// A paste that waits on the main thread.
    private final class Paste: @unchecked Sendable {
        let offer: ClipboardOffer
        let format: ClipboardFormat
        let isDone = DispatchSemaphore(value: 0)
        var data: Data?  // Written once, before isDone.
        init(_ offer: ClipboardOffer, _ format: ClipboardFormat) {
            (self.offer, self.format) = (offer, format)
        }
    }

    private struct Sending {
        let change: UInt32
        let format: ClipboardFormat
        var data: Data
    }

    /// What the main thread has for a connection's thread.
    private enum Note {
        case offer(ClipboardGroup.Offer)
        case contents(change: UInt32, ClipboardFormat, onlyIfSmall: Bool, Data?)
    }

    /// One accepted connection.
    private final class Run: @unchecked Sendable {
        let owner: Data
        // Guarded by the clipboard's lock.
        var isServing = false  // Its first offer is among the notes, or was sent.
        var notes: [Note] = []
        var pastes: [Paste] = []
        init(owner: Data) { self.owner = owner }
    }

    private let pasteboard: any Pasteboard
    private let askToRead: @Sendable () -> Void
    private let lock = NSLock()

    // Guarded by lock.
    private var permitted = false
    private var sessions: [Data: Session] = [:]  // Those that were started.
    private var group = ClipboardGroup()
    private var lookedAt = -Double.infinity
    private var mayRead = true
    private var lastProblem: String?
    private var onChange: @Sendable () -> Void = {}

    // Used on the main thread only.
    private var lastChange = 0
    private var ourChange: Int?  // What we put there from another computer.
    private var sentChange: Int?  // What was copied here and offered.
    private var wasSharing = false

    /// `askToRead` runs on the main thread when the owner allows sharing.
    public init(pasteboard: any Pasteboard, askToRead: @escaping @Sendable () -> Void = {}) {
        self.pasteboard = pasteboard
        self.askToRead = askToRead
    }

    public var status: ClipboardStatus {
        lock.withLock {
            ClipboardStatus(isAllowed: permitted, mayRead: mayRead, problem: lastProblem)
        }
    }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    public func setPermitted(_ isPermitted: Bool) {
        lock.withLock {
            permitted = isPermitted
            lastProblem = nil
        }
        notify()
        guard !isPermitted else { return }
        failPastes()
        DispatchQueue.main.async {
            self.withdraw()
            self.removePromises()
        }
    }

    /// Lets macOS ask the owner, who has just allowed sharing.
    func requestReading() {
        DispatchQueue.main.async {
            if !self.pasteboard.mayRead { self.askToRead() }
            self.checkReading()
        }
    }

    /// The keys decide between two copies with the same number, so both ends must use the same
    /// ones: the lower wins.
    func start(sessionID: Data, streamID: UInt32, ownKey: Data, peerKey: Data) -> Data {
        let created = StreamTicket(sessionID: sessionID, streamID: streamID)
        lock.withLock {
            group.ownKey = ownKey
            sessions[sessionID] = Session(owner: peerKey, ticket: created)
        }
        return created.token
    }

    func stop(for sessionID: Data) { stop { $0 == sessionID } }

    /// Ends them all.
    func stop() { stop { _ in true } }

    private func stop(_ isEnding: (Data) -> Bool) {
        let ending = lock.withLock { () -> [Run] in
            let ending = sessions.filter { isEnding($0.key) }
            for id in ending.keys { sessions[id] = nil }
            return ending.values.compactMap(\.run)
        }
        ending.forEach(end)  // Also in time when the app quits.
    }

    /// Lets apps that wait for this connection go on, and takes back what it promised.
    private func end(_ run: Run) {
        fail(lock.withLock {
            run.isServing = false
            defer { run.pastes = [] }
            return run.pastes
        })
        DispatchQueue.main.async { self.removePromises(of: run) }
    }

    /// Serves one connection until it ends. A wrong attach returns at once.
    func attach(_ connection: SecureConnection) {
        guard let bytes = try? connection.read(count: ClipboardLimits.attachBytes),
              let attach = try? ProtocolCore.parseClipboardAttach(bytes)
        else { return }
        serve(connection, as: attach)
    }

    /// The same for a connection that this Mac opened. `attach` has the token that `start`
    /// returned here, not the one that the other computer wanted to see.
    func serve(_ connection: SecureConnection, as attach: ClipboardAttach) {
        guard let mine = lock.withLock({ () -> Run? in
                  guard let owner = sessions[attach.sessionID]?.owner,
                        sessions[attach.sessionID]!.ticket.use(
                            sessionID: attach.sessionID, streamID: attach.streamID,
                            token: attach.token
                        ) else { return nil }
                  let run = Run(owner: owner)
                  sessions[attach.sessionID]?.run = run
                  return run
              })
        else { return }
        // Kinds and sizes only, never contents.
        Self.log.notice("clipboard connected")
        DispatchQueue.main.async { self.begin(mine, of: attach.sessionID) }
        serve(connection, of: attach.sessionID, as: mine)
        end(mine)
        lock.withLock {
            if sessions[attach.sessionID]?.run === mine { sessions[attach.sessionID]?.run = nil }
        }
        Self.log.notice("clipboard disconnected")
    }

    // MARK: - A connection's thread

    private func serve(_ connection: SecureConnection, of sessionID: Data, as mine: Run) {
        var link = ClipboardLink()
        var sending: Sending?
        var small: ClipboardOffer?  // Its text is fetched before it is put on the clipboard.
        var isSmallFirst = false
        var hasOffered = false
        var header: ClipboardHeader?  // Of a message whose payload is still arriving.
        func send(_ message: ClipboardMessage) throws {
            try connection.tls.sendAll(message.encoded())
        }
        func handle(_ event: ClipboardLink.Event) throws {
            switch event {
            case .offered(let news, let isFirst):
                let isNewest = lock.withLock { group.received(news, from: mine.owner) }
                guard isNewest, isPermitted else { return }
                small = nil
                Self.log.notice("the client copied: \(Self.names(news.formats), privacy: .public)")
                guard !news.formats.isEmpty else {
                    DispatchQueue.main.async {
                        guard self.isNewest(news.change, from: mine) else { return }
                        self.removePromises()
                    }
                    return
                }
                let offer = ClipboardOffer(change: news.change, formats: news.formats)
                if offer.formats.contains(.text), let request = link.fetch(
                    .text, of: offer, onlyIfSmall: true, at: Self.now)
                {
                    (small, isSmallFirst) = (offer, isFirst)
                    try send(request)
                } else {
                    put(offer, text: nil, from: mine, isFirst: isFirst)
                }
            case .fetched(let offer, let format, let result):
                if small == offer, format == .text {
                    small = nil
                    switch result {
                    case .success(let data): Self.log.notice("received \(data.count) bytes of text")
                    case .failure(let error):
                        Self.log.notice("text not sent at once: \(String(describing: error), privacy: .public)")
                    }
                    put(offer, text: try? result.get(), from: mine, isFirst: isSmallFirst)
                } else {
                    finishPaste(offer, format, result, from: mine)
                }
            case .requested(let change, let format, let onlyIfSmall):
                guard sending == nil else { throw InputStreamError.malformed }
                guard isPermitted else {
                    return try send(.refuse(change: change, format, .permission))
                }
                guard change == lock.withLock({ group.ownNumber }) else {
                    return try send(.refuse(change: change, format, .changed))
                }
                read(format, change: change, onlyIfSmall: onlyIfSmall, for: mine)
            case .cancelled:
                if let stopped = sending {
                    sending = nil
                    try send(.refuse(change: stopped.change, stopped.format, .changed))
                }
            }
        }
        do {
            while lock.withLock({ sessions[sessionID]?.run === mine }) {
                // Nothing may go out before our first offer, so messages wait for it.
                while hasOffered, let message = try Self.nextMessage(connection, &header) {
                    if let event = try link.receive(message, at: Self.now) { try handle(event) }
                }
                for note in takeNotes(of: mine) {
                    switch note {
                    case .offer(let offer):
                        if hasOffered {
                            small = nil  // This Mac's copy is newer.
                            Self.log.notice("copied here: \(Self.names(offer.formats), privacy: .public)")
                        }
                        hasOffered = true
                        try send(link.offer(offer))
                    case .contents(let change, let format, let onlyIfSmall, let data):
                        switch ClipboardContents.convert(data, format, onlyIfSmall: onlyIfSmall) {
                        case .success(let ready):
                            Self.log.notice("sending \(ready.count) bytes")
                            sending = Sending(change: change, format: format, data: ready)
                        case .failure(let refusal):
                            Self.log.notice("not sent: \(String(describing: refusal.reason), privacy: .public)")
                            try send(.refuse(change: change, format, refusal.reason))
                        }
                    }
                }
                if let paste = lock.withLock({ mine.pastes.first }), let request = link.fetch(
                    paste.format, of: paste.offer, at: Self.now)
                {
                    try send(request)
                }
                if let (message, event) = link.tick(at: Self.now) {
                    try send(message)
                    try handle(event)
                }
                if var current = sending {
                    // One part at a time, so that a cancel or an offer is heard in between.
                    let isStopped = !isPermitted
                    if isStopped {
                        try send(.refuse(change: current.change, current.format, .permission))
                    } else {
                        let part = current.data.prefix(ClipboardLimits.partBytes)
                        current.data = current.data.dropFirst(part.count)
                        try send(.data(
                            change: current.change, current.format, Data(part),
                            isLast: current.data.isEmpty))
                    }
                    sending = isStopped || current.data.isEmpty ? nil : current
                }
                if isTimeToLook() { DispatchQueue.main.async { self.look() } }
                try connection.receive(waitingUpTo: sending == nil ? Self.pollMilliseconds : 0)
            }
        } catch {
            // Lost or wrong; the client starts the stream again.
        }
    }

    private static func nextMessage(
        _ connection: SecureConnection, _ header: inout ClipboardHeader?
    ) throws -> ClipboardMessage? {
        if header == nil {
            guard let bytes = connection.take(count: ClipboardLimits.headerBytes) else { return nil }
            header = try ClipboardHeader(bytes)
        }
        guard let current = header, let payload = connection.take(count: current.payloadBytes) else {
            return nil
        }
        header = nil
        return try ClipboardMessage(current, payload: payload)
    }

    private var isPermitted: Bool { lock.withLock { permitted } }

    /// One look serves all connections.
    private func isTimeToLook() -> Bool {
        lock.withLock {
            let now = Self.now
            guard now - lookedAt >= Self.lookInterval else { return false }
            lookedAt = now
            return true
        }
    }

    private func takeNotes(of run: Run) -> [Note] {
        lock.withLock {
            defer { run.notes = [] }
            return run.notes
        }
    }

    private func finishPaste(
        _ offer: ClipboardOffer, _ format: ClipboardFormat, _ result: Result<Data, ClipboardFetchError>,
        from run: Run
    ) {
        let done = lock.withLock { () -> [Paste] in
            let done = run.pastes.filter { $0.offer == offer && $0.format == format }
            run.pastes.removeAll { $0.offer == offer && $0.format == format }
            if case .failure(let error) = result { lastProblem = Self.explain(error) } else { lastProblem = nil }
            return done
        }
        for paste in done {
            paste.data = try? result.get()
            paste.isDone.signal()
        }
        // How it went, never what it was.
        switch result {
        case .success(let data): Self.log.notice("pasted \(data.count) bytes from the client")
        case .failure(let error):
            Self.log.notice("nothing to paste: \(String(describing: error), privacy: .public)")
        }
        notify()
    }

    private func failPastes() {
        fail(lock.withLock {
            servingRuns.flatMap { run -> [Paste] in
                defer { run.pastes = [] }
                return run.pastes
            }
        })
    }

    private func fail(_ pastes: [Paste]) { pastes.forEach { $0.isDone.signal() } }

    private static func names(_ formats: Set<ClipboardFormat>) -> String {
        formats.isEmpty
            ? "nothing to share" : formats.map { "\($0)" }.sorted().joined(separator: " and ")
    }

    private static func explain(_ error: ClipboardFetchError) -> String {
        switch error {
        case .refused(.tooBig): "The last thing you pasted was too big to share."
        case .refused(.changed): "The client copied something else before you pasted."
        case .refused(.permission): "The client doesn't share its clipboard."
        case .tooSlow: "The last paste took too long to arrive."
        case .refused, .invalid, .disconnected: "The last paste couldn't be fetched."
        }
    }

    private static var now: Double {
        Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000_000
    }

    private func notify() { lock.withLock { onChange }() }

    // MARK: - The main thread

    /// Gives a connection its first offer. What was copied before sharing is never announced.
    private func begin(_ run: Run, of sessionID: Data) {
        if lock.withLock({ servingRuns.isEmpty }) {
            checkReading()
            let change = pasteboard.changeCount
            wasSharing = lock.withLock { permitted && mayRead }
            if !wasSharing || sentChange != change {
                // Copied while nobody was connected, so nobody was offered it.
                sentChange = nil
                lock.withLock { group.forgetOwn() }
            }
            lastChange = change
        } else {
            look()
        }
        lock.withLock {
            guard sessions[sessionID]?.run === run else { return }
            run.notes = [.offer(group.report)]
            run.isServing = true
        }
    }

    /// Needs the lock.
    private var servingRuns: [Run] { sessions.values.compactMap(\.run).filter(\.isServing) }

    private func isNewest(_ number: UInt32, from run: Run) -> Bool {
        lock.withLock { group.isNewest(number, from: run.owner) }
    }

    private func checkReading() {
        let may = pasteboard.mayRead
        let isNew = lock.withLock { () -> Bool in
            defer { mayRead = may }
            return mayRead != may
        }
        if isNew { notify() }
    }

    private func look() {
        guard lock.withLock({ !servingRuns.isEmpty }) else { return }
        checkReading()
        let isSharing = lock.withLock { permitted && mayRead }
        guard isSharing else { return withdraw() }
        let change = pasteboard.changeCount
        guard wasSharing else {
            // It may have been copied since the last look, but before the owner allowed this.
            (wasSharing, lastChange) = (true, change)
            return
        }
        guard change != lastChange else { return }
        lastChange = change
        guard change != ourChange else { return }  // It came from another computer.
        sentChange = change
        let formats = pasteboard.formats()
        lock.withLock { announce(group.copied(formats)) }
    }

    /// Ends sharing what is on this Mac's clipboard.
    private func withdraw() {
        lastChange = pasteboard.changeCount
        guard wasSharing else { return }
        (wasSharing, sentChange) = (false, nil)
        lock.withLock { announce(group.stopSharing()) }
    }

    /// Needs the lock, so that every connection gets the offers in order.
    private func announce(_ offer: ClipboardGroup.Offer?) {
        guard let offer else { return }
        for run in servingRuns { run.notes.append(.offer(offer)) }
    }

    private func read(
        _ format: ClipboardFormat, change: UInt32, onlyIfSmall: Bool, for run: Run
    ) {
        DispatchQueue.main.async {
            // Something else may have been copied since, and that is announced next.
            let isSame = self.sentChange == self.pasteboard.changeCount && self.pasteboard.mayRead
                && self.lock.withLock { self.group.ownNumber == change }
            let data = isSame ? self.pasteboard.read(format) : nil
            self.lock.withLock {
                guard run.isServing else { return }
                run.notes.append(.contents(change: change, format, onlyIfSmall: onlyIfSmall, data))
            }
        }
    }

    private func put(_ offer: ClipboardOffer, text: Data?, from run: Run, isFirst: Bool) {
        DispatchQueue.main.async {
            guard self.lock.withLock({ run.isServing && self.permitted }) else { return }
            var promised = offer.formats
            if text != nil { promised.remove(.text) }
            // A copy made here a moment ago is announced next, and is the newer one.
            if self.pasteboard.changeCount != self.lastChange { self.look() }
            guard self.isNewest(offer.change, from: run) else { return }
            // The first offer may be old, so it never replaces something that was copied here
            // and that nobody has been offered.
            let current = self.pasteboard.changeCount
            guard !isFirst || current == self.ourChange || current == self.sentChange else { return }
            let change = self.pasteboard.write(text: text, promised: promised) { [weak self] format in
                self?.paste(format, of: offer, from: run)
            }
            (self.ourChange, self.lastChange) = (change, change)
            self.promiser = promised.isEmpty ? nil : run
        }
    }
    /// The connection that delivers what we promised to apps.
    private var promiser: Run?

    /// An app waits for this.
    private func paste(_ format: ClipboardFormat, of offer: ClipboardOffer, from run: Run) -> Data? {
        let paste = Paste(offer, format)
        guard lock.withLock({ () -> Bool in
            guard run.isServing, permitted else { return false }
            run.pastes.append(paste)
            return true
        }) else { return nil }
        guard paste.isDone.wait(timeout: .now() + Self.pasteTimeout) == .success else {
            lock.withLock { run.pastes.removeAll { $0 === paste } }
            return nil
        }
        return paste.data
    }

    /// Takes back what can no longer be delivered. Text that arrived stays. Nil: whoever
    /// promised it.
    private func removePromises(of run: Run? = nil) {
        guard let promiser, run == nil || run === promiser, let ourChange else { return }
        self.promiser = nil
        pasteboard.clear(ifUnchangedSince: ourChange)
        // What is left there is still ours, and not a copy of the user's.
        if pasteboard.changeCount == ourChange + 1 {
            (lastChange, self.ourChange) = (ourChange + 1, ourChange + 1)
        }
    }
}
