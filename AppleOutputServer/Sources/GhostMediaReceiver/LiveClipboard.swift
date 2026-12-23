import Foundation
import GhostMediaAppleCore
import GhostMediaClipboard
import GhostMediaProtocolBridge
import os

/// Shares this Mac's clipboard with one client over its own connection. The clipboard is
/// used only on the main thread, and that thread never waits for the network except while an
/// app pastes something that the client still has. Safe to call from any thread.
public final class LiveClipboard: @unchecked Sendable {
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "clipboard")
    private static let pollMilliseconds: UInt32 = 20
    /// How often to look for a new copy.
    private static let lookInterval = 0.25
    /// A little longer than the link allows a fetch.
    private static let pasteTimeout = 11.0

    /// One accepted connection.
    private final class Run {}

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

    /// What the main thread has for the connection's thread.
    private enum Note {
        case copied(Set<ClipboardFormat>)
        case contents(change: UInt32, ClipboardFormat, onlyIfSmall: Bool, Data?)
    }

    private let pasteboard: any Pasteboard
    private let askToRead: @Sendable () -> Void
    private let serving = NSLock()
    private let lock = NSLock()

    // Guarded by lock.
    private var permitted = false
    private var ticket: StreamTicket?  // Nil unless started.
    private var run: Run?
    private var notes: [Note] = []
    private var pastes: [Paste] = []
    private var isServing = false
    private var mayRead = true
    private var lastProblem: String?
    private var onChange: @Sendable () -> Void = {}

    // Used on the main thread only.
    private var lastChange = 0
    private var ourChange: Int?
    private var sentChange: Int?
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
        DispatchQueue.main.async { self.removePromises() }
    }

    /// Lets macOS ask the owner, who has just allowed sharing.
    func requestReading() {
        DispatchQueue.main.async {
            if !self.pasteboard.mayRead { self.askToRead() }
            self.checkReading()
        }
    }

    func start(sessionID: Data, streamID: UInt32) -> Data {
        let created = StreamTicket(sessionID: sessionID, streamID: streamID)
        lock.withLock { (ticket, run) = (created, nil) }
        return created.token
    }

    func stop() {
        lock.withLock { (ticket, run) = (nil, nil) }
        failPastes()
        DispatchQueue.main.async { self.removePromises() }  // Also in time when the app quits.
    }

    /// Serves one connection until it ends. A wrong attach returns at once.
    func attach(_ connection: SecureConnection) {
        let mine = Run()
        guard let bytes = try? connection.read(count: ClipboardLimits.attachBytes),
              let attach = try? ProtocolCore.parseClipboardAttach(bytes),
              lock.withLock({ () -> Bool in
                  guard ticket?.use(
                      sessionID: attach.sessionID, streamID: attach.streamID, token: attach.token
                  ) ?? false else { return false }
                  run = mine
                  return true
              })
        else { return }
        serving.withLock { serve(connection, as: mine) }
        lock.withLock { if run === mine { run = nil } }
    }

    // MARK: - The connection's thread

    private func serve(_ connection: SecureConnection, as mine: Run) {
        var link = ClipboardLink(isClient: false)
        var sending: Sending?
        var small: ClipboardOffer?  // Its text is fetched before it is put on the clipboard.
        var lookedAt = -Double.infinity
        header = nil
        lock.withLock { (notes, isServing) = ([], true) }
        // Kinds and sizes only, never contents.
        Self.log.notice("clipboard connected")
        DispatchQueue.main.async { self.beginLooking() }
        defer {
            Self.log.notice("clipboard disconnected")
            lock.withLock { isServing = false }
            failPastes()
            DispatchQueue.main.async { self.removePromises() }
        }
        func send(_ message: ClipboardMessage) throws {
            try connection.tls.sendAll(message.encoded())
        }
        func handle(_ event: ClipboardLink.Event) throws {
            switch event {
            case .offered(let offer):
                small = nil
                Self.log.notice("the client copied: \(Self.names(offer?.formats ?? []), privacy: .public)")
                guard let offer else {
                    DispatchQueue.main.async { self.removePromises() }
                    return
                }
                if offer.formats.contains(.text), let request = link.fetch(
                    .text, of: offer, onlyIfSmall: true, at: Self.now)
                {
                    small = offer
                    try send(request)
                } else {
                    put(offer, text: nil)
                }
            case .fetched(let offer, let format, let result):
                if small == offer, format == .text {
                    small = nil
                    switch result {
                    case .success(let data): Self.log.notice("received \(data.count) bytes of text")
                    case .failure(let error):
                        Self.log.notice("text not sent at once: \(String(describing: error), privacy: .public)")
                    }
                    put(offer, text: try? result.get())
                } else {
                    finishPaste(offer, format, result)
                }
            case .requested(let change, let format, let onlyIfSmall):
                guard sending == nil else { throw InputStreamError.malformed }
                guard isPermitted else {
                    return try send(.refuse(change: change, format, .permission))
                }
                guard change == link.sent else {
                    return try send(.refuse(change: change, format, .changed))
                }
                read(format, change: change, onlyIfSmall: onlyIfSmall)
            case .cancelled:
                if let stopped = sending {
                    sending = nil
                    try send(.refuse(change: stopped.change, stopped.format, .changed))
                }
            }
        }
        do {
            while lock.withLock({ run === mine }) {
                while let message = try nextMessage(connection) {
                    if let event = try link.receive(message, isAllowed: isPermitted, at: Self.now) {
                        try handle(event)
                    }
                }
                for note in takeNotes() {
                    switch note {
                    case .copied(let formats):
                        small = nil  // This Mac's copy is newer.
                        Self.log.notice("copied here: \(Self.names(formats), privacy: .public)")
                        try send(link.copied(formats))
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
                if let paste = nextPaste(), let request = link.fetch(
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
                if Self.now - lookedAt >= Self.lookInterval {
                    lookedAt = Self.now
                    DispatchQueue.main.async { self.look() }
                }
                try connection.receive(waitingUpTo: sending == nil ? Self.pollMilliseconds : 0)
            }
        } catch {
            // Lost or wrong; the client starts the stream again.
        }
    }

    /// Of a message whose payload is still arriving. Guarded by serving.
    private var header: ClipboardHeader?

    private func nextMessage(_ connection: SecureConnection) throws -> ClipboardMessage? {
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

    private func takeNotes() -> [Note] {
        lock.withLock {
            defer { notes = [] }
            return notes
        }
    }

    /// The oldest paste that waits, if none is being fetched.
    private func nextPaste() -> Paste? { lock.withLock { pastes.first } }

    private func finishPaste(
        _ offer: ClipboardOffer, _ format: ClipboardFormat, _ result: Result<Data, ClipboardFetchError>
    ) {
        let done = lock.withLock { () -> [Paste] in
            let done = pastes.filter { $0.offer == offer && $0.format == format }
            pastes.removeAll { $0.offer == offer && $0.format == format }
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
        let failed = lock.withLock {
            defer { pastes = [] }
            return pastes
        }
        failed.forEach { $0.isDone.signal() }
    }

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

    /// What was copied before the connection is never announced.
    private func beginLooking() {
        lastChange = pasteboard.changeCount
        sentChange = nil
        wasSharing = false
        checkReading()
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
        checkReading()
        let isSharing = lock.withLock { permitted && mayRead && isServing }
        defer { wasSharing = isSharing }
        let change = pasteboard.changeCount
        guard isSharing else {
            lastChange = change
            if wasSharing {
                sentChange = nil
                note(.copied([]))
            }
            return
        }
        guard change != lastChange else { return }
        lastChange = change
        guard change != ourChange else { return }  // It came from the client.
        sentChange = change
        note(.copied(pasteboard.formats()))
    }

    private func read(_ format: ClipboardFormat, change: UInt32, onlyIfSmall: Bool) {
        DispatchQueue.main.async {
            // Something else may have been copied since, and that is announced next.
            let isSame = self.sentChange == self.pasteboard.changeCount && self.pasteboard.mayRead
            self.note(.contents(
                change: change, format, onlyIfSmall: onlyIfSmall,
                isSame ? self.pasteboard.read(format) : nil))
        }
    }

    private func note(_ note: Note) { lock.withLock { if isServing { notes.append(note) } } }

    private func put(_ offer: ClipboardOffer, text: Data?) {
        DispatchQueue.main.async {
            guard self.lock.withLock({ self.isServing && self.permitted }) else { return }
            var promised = offer.formats
            if text != nil { promised.remove(.text) }
            // A copy made here a moment ago is announced next, and is the newer one.
            if self.pasteboard.changeCount != self.lastChange { self.look() }
            let change = self.pasteboard.write(text: text, promised: promised) { [weak self] format in
                self?.paste(format, of: offer)
            }
            (self.ourChange, self.lastChange) = (change, change)
            self.hasPromises = !promised.isEmpty
        }
    }
    private var hasPromises = false

    /// An app waits for this.
    private func paste(_ format: ClipboardFormat, of offer: ClipboardOffer) -> Data? {
        let paste = Paste(offer, format)
        guard lock.withLock({ () -> Bool in
            guard isServing, run != nil, permitted else { return false }
            pastes.append(paste)
            return true
        }) else { return nil }
        guard paste.isDone.wait(timeout: .now() + Self.pasteTimeout) == .success else {
            lock.withLock { pastes.removeAll { $0 === paste } }
            return nil
        }
        return paste.data
    }

    /// Takes back what the client can no longer deliver. Text that arrived stays.
    private func removePromises() {
        guard hasPromises, let ourChange else { return }
        hasPromises = false
        pasteboard.clear(ifUnchangedSince: ourChange)
        if pasteboard.changeCount == ourChange + 1 { lastChange = pasteboard.changeCount }
    }
}
