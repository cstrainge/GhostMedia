import Foundation
import GhostMediaAppleSecurity
import GhostMediaClipboard
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// Stands in for the Mac's clipboard, so that nothing here can touch the user's.
private final class Board: Pasteboard, @unchecked Sendable {
    private let lock = NSLock()
    private var count = 7
    private var contents: [ClipboardFormat: Data] = [:]
    private var promised: Set<ClipboardFormat> = []
    private var provide: (@Sendable (ClipboardFormat) -> Data?)?
    private var allowed = true

    var changeCount: Int { lock.withLock { count } }
    var mayRead: Bool {
        get { lock.withLock { allowed } }
        set { lock.withLock { allowed = newValue } }
    }
    func formats() -> Set<ClipboardFormat> { lock.withLock { promised.union(contents.keys) } }
    func read(_ format: ClipboardFormat) -> Data? { lock.withLock { contents[format] } }
    func write(
        text: Data?, promised: Set<ClipboardFormat>,
        provide: @escaping @Sendable (ClipboardFormat) -> Data?
    ) -> Int {
        lock.withLock {
            count += 1
            contents = text.map { [.text: $0] } ?? [:]
            (self.promised, self.provide) = (promised, provide)
            return count
        }
    }
    func clear(ifUnchangedSince change: Int) {
        lock.withLock {
            guard count == change else { return }
            count += 1
            (contents, promised, provide) = ([:], [], nil)
        }
    }
    /// Someone copies on this Mac.
    func copy(_ new: [ClipboardFormat: Data]) {
        lock.withLock {
            count += 1
            (contents, promised, provide) = (new, [], nil)
        }
    }
    /// An app pastes, on the main thread as macOS does it. It does not use Swift's shared
    /// threads, which the tests that run at the same time can keep busy.
    func paste(_ format: ClipboardFormat) -> Pasted {
        let provide = lock.withLock { self.provide }
        let pasted = Pasted()
        DispatchQueue.main.async {
            pasted.data = provide?(format)
            pasted.isDone.signal()
        }
        return pasted
    }
}

private final class Pasted: @unchecked Sendable {
    let isDone = DispatchSemaphore(value: 0)
    var data: Data?  // Written once, before isDone.
    func wait() -> Data? {
        isDone.wait()
        return data
    }
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<600 where !condition() { Thread.sleep(forTimeInterval: 0.005) }
    return condition()
}

private func bytes(_ hex: String) -> Data {
    Data(stride(from: 0, to: hex.count, by: 2).map {
        UInt8(hex.dropFirst($0).prefix(2), radix: 16)!
    })
}

/// The client's end of one clipboard connection.
private final class Wire: @unchecked Sendable {
    let tls: TLSClient
    init(_ tls: TLSClient) { self.tls = tls }
    func send(_ message: ClipboardMessage) throws { try tls.send(message.encoded()) }
    func next() throws -> ClipboardMessage {
        let header = try ClipboardHeader(Data(tls.read(ClipboardLimits.headerBytes)))
        let payload = header.payloadBytes == 0 ? Data() : Data(try tls.read(header.payloadBytes))
        return try ClipboardMessage(header, payload: payload)
    }
}

private final class Rig {
    let board = Board()
    let clipboard: LiveClipboard
    let server: ReceiverServer
    let control: TLSClient
    let capability: Bool?
    private let identity: AppleOutputIdentity
    private let windows: ClientIdentity
    private let session: String
    private var id = 2
    private var streamID = 0

    init(offers: Bool = true, permitted: Bool = true) throws {
        identity = try AppleOutputIdentity.ephemeral()
        windows = try ClientIdentity()
        clipboard = LiveClipboard(pasteboard: board)
        clipboard.setPermitted(permitted)
        let server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity, clientSPKIDigest: windows.digest, tcpPort: 0, udpPort: 0),
            sink: SilentOutput(), clipboard: clipboard)
        self.server = server
        Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
        control = try TLSClient(
            port: server.tcpPort(), identity: windows, server: identity.spkiDigest)
        let offer = offers ? #","clipboard":true"# : ""
        try control.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152\#(offer)}"#)
        let hello = try control.json()["result"] as! [String: Any]
        capability = (hello["capabilities"] as! [String: Any])["clipboard"] as? Bool
        session = hello["session_id"] as! String
        try control.request(#"{"v":1,"id":2,"type":"transport.bind","session_id":"\#(session)","udp_port":49152}"#)
        _ = try control.json()
    }
    deinit { server.cancel() }

    private func ask(_ type: String, _ fields: String) throws -> [String: Any] {
        id += 1
        try control.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        let message = try control.json()
        return (message["result"] ?? message["error"]) as! [String: Any]
    }
    func start() throws -> String {
        if streamID == 0 {
            streamID = try ask("stream.open", #","kind":"clipboard""#)["stream_id"] as! Int
        }
        return try ask("stream.start", #","stream_id":\#(streamID),"direction":"both""#)["attach_token"] as! String
    }
    func close() throws { _ = try ask("stream.close", #","stream_id":\#(streamID)"#) }
    func attach(token: String) throws -> Wire {
        let tls = try TLSClient(port: server.tcpPort(), identity: windows, server: identity.spkiDigest)
        try tls.send(Data("GMC1".utf8) + bytes(session) + Data([0, 0, 0, UInt8(streamID)]) + bytes(token))
        return Wire(tls)
    }
    /// Attached, and both have sent their first offers.
    func connect(_ first: ClipboardMessage = .offer(change: 0, seen: 0, [])) throws -> Wire {
        let wire = try attach(token: start())
        #expect(try wire.next() == .offer(change: 0, seen: 0, []))
        try wire.send(first)
        return wire
    }
}

@Test func theClipboardIsOnlyMentionedToAClientThatOffersIt() throws {
    #expect(try Rig().capability == true)
    #expect(try Rig(offers: false).capability == nil)
}

@Test func aClipboardTokenWorksOnce() throws {
    let rig = try Rig()
    let token = try rig.start()
    #expect(throws: (any Error).self) { try rig.attach(token: String(repeating: "0", count: 64)).next() }
    let wire = try rig.attach(token: token)
    #expect(try wire.next() == .offer(change: 0, seen: 0, []))
    #expect(throws: (any Error).self) { try rig.attach(token: token).next() }
    rig.board.copy([.text: Data("a".utf8)])
    #expect(try wire.next() == .offer(change: 1, seen: 1, [.text]))
}

@Test func whatIsCopiedOnTheMacReachesTheClient() throws {
    let rig = try Rig()
    rig.board.copy([.text: Data("before".utf8)])
    let wire = try rig.connect()
    let long = String(repeating: "line\r\n", count: 20_000)
    rig.board.copy([.text: Data(long.utf8)])
    // The first offer: what was there before the connection is not mentioned.
    #expect(try wire.next() == .offer(change: 1, seen: 1, [.text]))
    try wire.send(.request(change: 1, .text, onlyIfSmall: true))
    #expect(try wire.next() == .refuse(change: 1, .text, .notSmall))
    try wire.send(.request(change: 1, .text, onlyIfSmall: false))
    var received = Data()
    while case .data(1, .text, let part, let isLast) = try wire.next() {
        received += part
        if isLast { break }
    }
    #expect(received == Data(long.replacingOccurrences(of: "\r\n", with: "\n").utf8))
    // An old copy cannot be fetched any more.
    rig.board.copy([:])
    #expect(try wire.next() == .offer(change: 2, seen: 2, []))
    try wire.send(.request(change: 1, .text, onlyIfSmall: false))
    #expect(try wire.next() == .refuse(change: 1, .text, .changed))
}

@Test func smallTextFromTheClientArrivesAtOnceAndIsNotSentBack() throws {
    let rig = try Rig()
    let wire = try rig.connect()
    try wire.send(.offer(change: 1, seen: 1, [.text, .png]))
    #expect(try wire.next() == .request(change: 1, .text, onlyIfSmall: true))
    try wire.send(.data(change: 1, .text, Data("hi\n".utf8), isLast: true))
    #expect(eventually { rig.board.read(.text) == Data("hi\n".utf8) })
    #expect(rig.board.formats() == [.text, .png])
    Thread.sleep(forTimeInterval: 0.6)
    rig.board.copy([.text: Data("mine".utf8)])
    #expect(try wire.next() == .offer(change: 2, seen: 2, [.text]))
}

@Test func anImageIsFetchedWhenItIsPasted() throws {
    let rig = try Rig()
    let wire = try rig.connect()
    try wire.send(.offer(change: 1, seen: 1, [.png]))
    #expect(eventually { rig.board.formats() == [.png] })
    let board = rig.board
    let image = try #require(Data(base64Encoded: "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="))
    let pasted = board.paste(.png)
    #expect(try wire.next() == .request(change: 1, .png, onlyIfSmall: false))
    try wire.send(.data(change: 1, .png, image.prefix(30), isLast: false))
    try wire.send(.data(change: 1, .png, image.dropFirst(30), isLast: true))
    #expect(pasted.wait() == image)
    // Too big: the app that pastes gets nothing, and the window says why.
    let refused = board.paste(.png)
    #expect(try wire.next() == .request(change: 1, .png, onlyIfSmall: false))
    try wire.send(.refuse(change: 1, .png, .tooBig))
    #expect(refused.wait() == nil)
    #expect(rig.clipboard.status.problem != nil)
    // Closing during a paste ends the wait, and takes the promise back.
    let lost = board.paste(.png)
    _ = try wire.next()
    try rig.close()
    #expect(lost.wait() == nil)
    #expect(eventually { rig.board.formats().isEmpty })
}

@Test func nothingIsSharedWithoutPermission() throws {
    let rig = try Rig(permitted: false)
    let wire = try rig.connect()
    rig.board.copy([.text: Data("secret".utf8)])
    try wire.send(.offer(change: 1, seen: 1, [.text]))
    Thread.sleep(forTimeInterval: 0.6)
    #expect(rig.board.read(.text) == Data("secret".utf8))
    rig.clipboard.setPermitted(true)
    Thread.sleep(forTimeInterval: 0.6)
    // Only what is copied from now on.
    rig.board.copy([.text: Data("new".utf8)])
    #expect(try wire.next() == .offer(change: 2, seen: 2, [.text]))
    rig.clipboard.setPermitted(false)
    #expect(try wire.next() == .offer(change: 3, seen: 3, []))
    try wire.send(.request(change: 2, .text, onlyIfSmall: true))
    #expect(try wire.next() == .refuse(change: 2, .text, .permission))
}

@Test func aMacThatWouldAskEachTimeOnlyReceives() throws {
    let rig = try Rig()
    rig.board.mayRead = false
    let wire = try rig.connect()
    #expect(eventually { !rig.clipboard.status.mayRead })
    rig.board.copy([.text: Data("a".utf8)])
    Thread.sleep(forTimeInterval: 0.6)
    try wire.send(.offer(change: 1, seen: 1, [.text]))
    #expect(try wire.next() == .request(change: 1, .text, onlyIfSmall: true))
    try wire.send(.data(change: 1, .text, Data("b".utf8), isLast: true))
    #expect(eventually { rig.board.read(.text) == Data("b".utf8) })
}

@Test func anOldFirstOfferDoesNotReplaceWhatWasCopiedHere() throws {
    let rig = try Rig()
    rig.board.copy([.text: Data("mine".utf8)])
    let wire = try rig.connect(.offer(change: 7, seen: 7, [.text]))
    #expect(try wire.next() == .request(change: 7, .text, onlyIfSmall: true))
    try wire.send(.data(change: 7, .text, Data("old".utf8), isLast: true))
    Thread.sleep(forTimeInterval: 0.6)
    #expect(rig.board.read(.text) == Data("mine".utf8))
    // It taught this Mac how far the others are.
    rig.board.copy([.text: Data("next".utf8)])
    #expect(try wire.next() == .offer(change: 8, seen: 8, [.text]))
    // A computer that connects again is told of it, because it can still be fetched.
    let again = try rig.attach(token: rig.start())
    #expect(try again.next() == .offer(change: 8, seen: 8, [.text]))
    try again.send(.offer(change: 7, seen: 8, []))
    try again.send(.request(change: 8, .text, onlyIfSmall: true))
    #expect(try again.next() == .data(change: 8, .text, Data("next".utf8), isLast: true))
}

@Test func whatWasCopiedJustBeforeSharingBeganIsNotAnnounced() throws {
    let rig = try Rig(permitted: false)
    let wire = try rig.connect()
    for number: UInt32 in [1, 3] {
        rig.board.copy([.text: Data("private".utf8)])
        rig.clipboard.setPermitted(true)
        Thread.sleep(forTimeInterval: 0.6)
        rig.board.copy([.text: Data("shared".utf8), .png: Data([1])])
        #expect(try wire.next() == .offer(change: number, seen: number, [.text, .png]))
        rig.clipboard.setPermitted(false)
        #expect(try wire.next() == .offer(change: number + 1, seen: number + 1, []))
    }
}
