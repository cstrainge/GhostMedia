import CoreGraphics
import Foundation
import GhostMediaAppleSecurity
@testable import GhostMediaInput
import GhostMediaProtocolBridge
import Testing
import os

@testable import GhostMediaReceiver

/// Stands in for macOS, so nothing here can move the real pointer.
private final class Recorder: InputInjector, InputTargetEnvironment, @unchecked Sendable {
    enum Action: Equatable {
        case move(Int32, Int32)
        case button(InputButton, Bool)
        case key(MacKey, Bool)
        case scroll(Int32)
    }
    private let lock = NSLock()
    private var recorded: [Action] = []
    var actions: [Action] { lock.withLock { recorded } }
    private func add(_ action: Action) { lock.withLock { recorded.append(action) } }

    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {
        add(.move(countsX, countsY))
    }
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int) {
        add(.button(button, isDown))
    }
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) { add(.scroll(vertical)) }
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) { add(.key(key, isDown)) }

    let isLocked = false
    let layout = ScreenLayout(screens: [CGRect(x: 0, y: 0, width: 1000, height: 800)])
    let monitors = [
        DeskMonitor(
            id: 1, isMain: true, x: 0, y: 0, width: 1000, height: 800, pixelWidth: 2000,
            pixelHeight: 1600)
    ]
    let isPointerHeld = false
    func checkPointerHeld() -> Bool { false }
    let doubleClickInterval = 0.5
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<400 where !condition() { Thread.sleep(forTimeInterval: 0.005) }
    return condition()
}

private func hexBytes(_ text: String) -> [UInt8] {
    stride(from: 0, to: text.count, by: 2).map {
        UInt8(text.dropFirst($0).prefix(2), radix: 16)!
    }
}

/// The client's end of one input connection.
private final class Wire {
    let tls: TLSClient
    var codec = InputMessageCodec()
    /// What arrived about the desk.
    var desk: [DeskEvent] = []
    func send(_ event: DeskEvent) throws { try tls.send(codec.encode(event)) }
    /// Reads until something about the desk has arrived.
    func nextDesk() throws -> DeskEvent {
        while desk.isEmpty {
            let data = Data(try tls.read(InputMessageCodec.messageBytes))
            if InputMessageCodec.isDeskMessage(data) {
                desk.append(try codec.decodeDesk(data))
            } else {
                _ = try codec.decode(data)
            }
        }
        return desk.removeFirst()
    }
    init(_ tls: TLSClient) { self.tls = tls }
    func send(_ control: UInt32, _ event: InputEvent) throws {
        try tls.send(codec.encode(InputMessage(control: control, event: event)))
    }
    /// The next event other than `alive`.
    func next() throws -> InputEvent { try nextMessage().event }
    func nextMessage() throws -> InputMessage {
        while true {
            let data = Data(try tls.read(InputMessageCodec.messageBytes))
            if InputMessageCodec.isDeskMessage(data) {
                desk.append(try codec.decodeDesk(data))
                continue
            }
            let message = try codec.decode(data)
            if case .alive = message.event { continue }
            return message
        }
    }
    func isClosed() -> Bool {
        for _ in 0..<100 where (try? tls.read(InputMessageCodec.messageBytes)) == nil { return true }
        return false
    }
}

/// A server on loopback with one session.
private final class Rig {
    let recorder = Recorder()
    let input: LiveInput
    let server: ReceiverServer
    let control: TLSClient
    let capabilities: [String: Any]
    var streamID = 0
    private let identity: AppleOutputIdentity
    private let windows: ClientIdentity
    private let sessionID: [UInt8]
    private var id = 2

    init(
        permitted: Bool = true, offers: Bool = true, supports: Bool = true,
        source: MacInputSource? = nil
    ) throws {
        identity = try AppleOutputIdentity.ephemeral()
        windows = try ClientIdentity()
        input = LiveInput(injector: recorder, environment: recorder, source: source)
        input.isTapping = false
        input.setPermitted(permitted)
        let server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity, clientSPKIDigest: windows.digest, tcpPort: 0, udpPort: 0
            ),
            sink: SilentOutput(), input: supports ? input : nil
        )
        self.server = server
        Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
        control = try TLSClient(
            port: server.tcpPort(), identity: windows, server: identity.spkiDigest
        )
        let offer = offers ? #","input":true"# : ""
        try control.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152\#(offer)}"#)
        let hello = try control.json()["result"] as! [String: Any]
        capabilities = hello["capabilities"] as! [String: Any]
        let session = hello["session_id"] as! String
        sessionID = hexBytes(session)
        try control.request(#"{"v":1,"id":2,"type":"transport.bind","session_id":"\#(session)","udp_port":49152}"#)
        _ = try control.json()
    }

    deinit { server.cancel() }

    func ask(_ type: String, _ fields: String) throws -> [String: Any] {
        id += 1
        try control.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        let message = try control.json()
        return (message["result"] ?? message["error"]) as! [String: Any]
    }
    func open() throws -> [String: Any] {
        let reply = try ask("stream.open", #","kind":"input""#)
        streamID = reply["stream_id"] as? Int ?? 0
        return reply
    }
    func start() throws -> String {
        try ask("stream.start", #","stream_id":\#(streamID),"direction":"both""#)["attach_token"] as! String
    }
    func attach(token: String, stream: Int? = nil) throws -> Wire {
        let tls = try TLSClient(port: server.tcpPort(), identity: windows, server: identity.spkiDigest)
        try tls.send(Data("GMI2".utf8) + Data(sessionID) + Data([0, 0, 0, UInt8(stream ?? streamID)])
            + Data(hexBytes(token)))
        return Wire(tls)
    }
    /// A connection in control with the left button and a key held.
    func holdingLeft() throws -> Wire {
        _ = try open()
        let wire = try attach(token: start())
        try wire.send(1, .enter(.left, monitor: 1, position: 100))
        #expect(try wire.next() == .accept)
        try wire.send(1, .button(.left, isDown: true, InputTotals(x: 5)))
        try wire.send(1, .key(usagePage: 7, usage: 0x04, isDown: true))
        #expect(eventually { recorder.actions.last == .key(.ordinary(0), true) })
        #expect(eventually { input.status.isControlling })
        return wire
    }
    var isReleased: Bool { eventually {
        recorder.actions.suffix(2) == [.button(.left, false), .key(.ordinary(0), false)]
    } }
}

@Test
func inputIsOnlyMentionedToAClientThatOffersIt() throws {
    #expect(try Rig().capabilities["input"] as? Bool == true)
    #expect(try Rig(offers: false).capabilities["input"] == nil)
    let unsupported = try Rig(supports: false)
    #expect(unsupported.capabilities["input"] as? Bool == false)
    #expect(try unsupported.open()["code"] as? String == "STATE_CONFLICT")
}

@Test
func aClientControlsThePointerOverItsOwnConnection() throws {
    let rig = try Rig()
    #expect(try rig.open()["state"] as? String == "open")
    let wire = try rig.attach(token: rig.start())
    try wire.send(1, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .accept)
    // Several messages at once, then one in two pieces.
    var burst = Data()
    for step: Int32 in 1...50 {
        burst += try wire.codec.encode(
            InputMessage(control: 1, event: .move(InputTotals(x: step * 3, y: -step))))
    }
    try wire.tls.send(burst)
    let last = try wire.codec.encode(
        InputMessage(control: 1, event: .wheel(vertical: 120, horizontal: 0, InputTotals(x: 150, y: -50))))
    try wire.tls.send(last.prefix(7))
    Thread.sleep(forTimeInterval: 0.06)
    try wire.tls.send(last.dropFirst(7))
    #expect(eventually { rig.recorder.actions.last == .scroll(120) })
    #expect(rig.recorder.actions == [.move(0, 0)]
        + Array(repeating: .move(3, -1), count: 50) + [.scroll(120)])
    try wire.send(1, .alive(microseconds: 77))
    #expect(try wire.next() == .aliveReply(microseconds: 77))
    try wire.send(1, .leave(.shortcut))
    #expect(eventually { !rig.input.status.isControlling })
    // The connection stays for the next time.
    try wire.send(3, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .accept)
}

@Test
func anInputTokenWorksOnceAndOnlyForItsStream() throws {
    let rig = try Rig()
    _ = try rig.open()
    let old = try rig.start()
    let token = try rig.start()
    #expect(old != token)
    #expect(try rig.attach(token: old).isClosed())
    #expect(try rig.attach(token: String(repeating: "0", count: 64)).isClosed())
    #expect(try rig.attach(token: token, stream: rig.streamID + 1).isClosed())
    let wire = try rig.attach(token: token)
    try wire.send(1, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .accept)
    #expect(try rig.attach(token: token).isClosed())
    try wire.send(1, .alive(microseconds: 1))
    #expect(try wire.next() == .aliveReply(microseconds: 1))
}

@Test
func controlNeedsTheOwnersPermission() throws {
    let rig = try Rig(permitted: false)
    _ = try rig.open()
    let wire = try rig.attach(token: rig.start())
    try wire.send(1, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .refuse(.permission))
    #expect(rig.recorder.actions.isEmpty)
    rig.input.setPermitted(true)
    try wire.send(3, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .accept)
    try wire.send(3, .button(.left, isDown: true, InputTotals()))
    try wire.send(3, .key(usagePage: 7, usage: 0x04, isDown: true))
    #expect(eventually { rig.recorder.actions.last == .key(.ordinary(0), true) })
    rig.input.setPermitted(false)
    #expect(try wire.next() == .leave(.permission))
    #expect(rig.isReleased)
    try wire.send(5, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.next() == .refuse(.permission))
}

/// Each way a connection can end, with a button and a key held.
@Test(arguments: ["silence", "lost", "malformed", "stop", "close", "restart", "session", "quit"])
func everythingHeldIsReleasedWhenTheConnectionEnds(cause: String) throws {
    let rig = try Rig()
    var wire: Wire? = try rig.holdingLeft()
    let began = ContinuousClock.now
    switch cause {
    case "silence": break
    case "lost": wire = nil
    case "malformed": try wire?.tls.send(Data(count: 32))
    case "stop": _ = try rig.ask("stream.stop", #","stream_id":\#(rig.streamID)"#)
    case "close": _ = try rig.ask("stream.close", #","stream_id":\#(rig.streamID)"#)
    case "restart": _ = try rig.start()
    case "session": _ = try rig.ask("session.close", #","reason":"done""#)
    default:
        rig.server.cancel()
        // The app may exit as soon as this returns.
        #expect(rig.recorder.actions.last == .key(.ordinary(0), false))
    }
    #expect(rig.isReleased)
    let took = ContinuousClock.now - began
    if cause == "silence" {
        #expect(took > .seconds(0.8) && took < .seconds(1.3))
        try wire?.send(3, .enter(.left, monitor: 1, position: 0))
        #expect(try wire?.next() == .accept)
    } else {
        #expect(took < .seconds(0.5))
    }
    #expect(eventually { cause == "silence" || !rig.input.status.isControlling })
}

private let pcMonitor = DeskMonitor(
    id: 5, isMain: true, x: 0, y: 0, width: 3840, height: 2160, pixelWidth: 3840,
    pixelHeight: 2160)

@Test
func theDeskIsExchangedSavedAndArranged() throws {
    let rig = try Rig()
    let saved = OSAllocatedUnfairLock<[SavedDesk]>(initialState: [])
    rig.input.setDesk(SavedDesk()) { desk in saved.withLock { $0.append(desk) } }
    #expect(rig.input.desk == nil)
    _ = try rig.open()
    let wire = try rig.attach(token: rig.start())
    #expect(try wire.nextDesk() == .monitor(rig.recorder.monitors[0], number: 1, count: 1))
    try wire.send(.monitor(pcMonitor, number: 1, count: 1))
    #expect(try wire.nextDesk() == .place(nil))
    #expect(try wire.nextDesk() == .exit(DeskEdgePart(monitor: 5, edge: .right), number: 1, count: 1))
    #expect(eventually { rig.input.desk?.place.edge == .left })
    #expect(eventually { saved.withLock { $0.last } == SavedDesk(monitors: [pcMonitor]) })

    // The user puts the client above this Mac.
    rig.input.moveClient(x: 0, y: -5000)
    guard case .place(let place?) = try wire.nextDesk() else { throw InputStreamError.malformed }
    #expect(place.edge == .top && place.revision == 1)
    guard case .exit(let way?, _, _) = try wire.nextDesk() else { throw InputStreamError.malformed }
    #expect(way.monitor == 5 && way.edge == .bottom)
    #expect(saved.withLock { $0.last?.place } == place)

    // Only the exit that the client names leads home.
    try wire.send(.exit(DeskEdgePart(monitor: 1, edge: .top), number: 1, count: 1))
    try wire.send(1, .enter(.top, monitor: 1, position: 30000))
    #expect(try wire.next() == .accept)
    var total: Int32 = 0
    // An edge gives control back only once the pointer has been here for half a second.
    for _ in 0..<160 {
        total -= 30
        try wire.send(1, .move(InputTotals(y: total)))
        Thread.sleep(forTimeInterval: 0.005)
    }
    guard case .leave(.edge(.top, monitor: 1, _)) = try wire.next() else {
        Issue.record("control did not go home through the top")
        return
    }
    #expect(eventually { !rig.input.status.isControlling })
}

@Test
func theClientCanBeMovedWhileItIsAway() throws {
    let rig = try Rig()
    rig.input.setDesk(SavedDesk(monitors: [pcMonitor])) { _ in }
    rig.input.moveClient(x: 9000, y: 0)
    #expect(rig.input.desk?.place.edge == .right)
    _ = try rig.open()
    let wire = try rig.attach(token: rig.start())
    _ = try wire.nextDesk()
    try wire.send(.monitor(pcMonitor, number: 1, count: 1))
    guard case .place(let place?) = try wire.nextDesk() else { throw InputStreamError.malformed }
    #expect(place.edge == .right && place.revision == 1)
}

@Test
func aDeskListOutOfOrderClosesTheConnection() throws {
    let rig = try Rig()
    _ = try rig.open()
    let wire = try rig.attach(token: rig.start())
    try wire.send(.monitor(pcMonitor, number: 2, count: 2))
    #expect(wire.isClosed())
}

@Test
func bothDirectionsShareOneConnection() throws {
    let isHidden = OSAllocatedUnfairLock(initialState: false)
    let source = MacInputSource(pointer: SourcePointer(
        place: { .zero }, move: { _ in }, setHidden: { new in isHidden.withLock { $0 = new } },
        blocker: { nil }, mustStop: { nil }))
    let rig = try Rig(source: source)
    _ = try rig.open()
    let wire = try rig.attach(token: rig.start())
    try wire.send(.monitor(
        DeskMonitor(
            id: 9, isMain: true, x: 0, y: 0, width: 2000, height: 1600, pixelWidth: 2000,
            pixelHeight: 1600), number: 1, count: 1))
    #expect(eventually { rig.input.isClientHere })
    func push() {
        for _ in 0..<6 {
            let event = CGEvent(
                mouseEventSource: nil, mouseType: .mouseMoved,
                mouseCursorPosition: CGPoint(x: 0, y: 400), mouseButton: .left)!
            event.setIntegerValueField(.mouseEventDeltaX, value: -10)
            _ = source.handle(.mouseMoved, event, isTaking: false)
        }
    }
    // The connection's thread gets the desk a moment after it is known here.
    #expect(eventually { push(); return source.isActive })
    let ask = try wire.nextMessage()
    #expect(ask.control == 2)
    guard case .enter(.right, 9, _) = ask.event else { Issue.record("not an enter"); return }
    // Before that, the client was told the way back.
    #expect(wire.desk.contains(.exit(DeskEdgePart(monitor: 9, edge: .right), number: 1, count: 1)))
    try wire.send(2, .accept)
    #expect(eventually { isHidden.withLock { $0 } })

    // The client cannot take control meanwhile.
    try wire.send(1, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.nextMessage() == InputMessage(control: 1, event: .refuse(.busy)))

    // Afterwards it can, and then this Mac's movement stays here.
    try wire.send(2, .leave(.localInput))
    #expect(eventually { !isHidden.withLock { $0 } })
    try wire.send(3, .enter(.left, monitor: 1, position: 0))
    #expect(try wire.nextMessage() == InputMessage(control: 3, event: .accept))
    #expect(eventually { rig.input.status.isControlling })
    Thread.sleep(forTimeInterval: 0.05)
    push()
    #expect(!source.isActive)
    try wire.send(3, .move(InputTotals(x: 7)))
    #expect(eventually { rig.recorder.actions.contains(.move(7, 0)) })
}

@Test func onlyOneComputerAtATimeControlsThisMac() throws {
    let identity = try AppleOutputIdentity.ephemeral(), recorder = Recorder()
    let keys = [try ClientIdentity(), try ClientIdentity()]
    let input = LiveInput(injector: recorder, environment: recorder)
    input.isTapping = false
    let server = try ReceiverServer(
        configuration: ReceiverConfiguration(
            identity: identity, clients: keys.map { ReceiverClient(spkiDigest: $0.digest) },
            tcpPort: 0, udpPort: 0
        ),
        sink: SilentOutput(), input: input
    )
    defer { server.cancel() }
    for _ in 0..<2 {
        Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
    }
    var id = 2
    func ask(_ tls: TLSClient, _ type: String, _ fields: String) throws -> [String: Any] {
        id += 1
        try tls.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        return try tls.json()
    }
    let computers = try keys.map { key in
        let tls = try TLSClient(port: server.tcpPort(), identity: key, server: identity.spkiDigest)
        try tls.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152,"input":true}"#)
        let session = (try tls.json()["result"] as! [String: Any])["session_id"] as! String
        try tls.request(#"{"v":1,"id":2,"type":"transport.bind","session_id":"\#(session)","udp_port":49152}"#)
        _ = try tls.json()
        let stream = (try ask(tls, "stream.open", #","kind":"input""#)["result"] as! [String: Any])["stream_id"] as! Int
        return (tls: tls, stream: stream)
    }
    func start(_ index: Int) throws -> [String: Any] {
        try ask(computers[index].tls, "stream.start", #","stream_id":\#(computers[index].stream),"direction":"both""#)
    }
    #expect(try start(0)["result"] != nil)
    let refusal = try #require(try start(1)["error"] as? [String: Any])
    #expect(refusal["code"] as? String == "RESOURCE_BUSY")
    #expect(refusal["retryable"] as? Bool == true)
    _ = try ask(computers[0].tls, "stream.stop", #","stream_id":\#(computers[0].stream)"#)
    #expect(try start(1)["result"] != nil)  // The same stream, asked again.
}
