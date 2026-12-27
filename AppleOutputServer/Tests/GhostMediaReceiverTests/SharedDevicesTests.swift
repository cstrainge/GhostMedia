import CoreGraphics
import CoreVideo
import Foundation
import GhostMediaAppleSecurity
import GhostMediaClipboard
@testable import GhostMediaInput
import GhostMediaProtocolBridge
import GhostMediaVideo
import Testing

@testable import GhostMediaReceiver

final class SharedCamera: CameraCapture, @unchecked Sendable {
    private let lock = NSLock()
    private var onPicture: (@Sendable (CVPixelBuffer, UInt64) -> Void)?
    private var changes: [Int] = []
    let isAvailable = true
    let cameras: [CameraChoice] = []
    let selectedCameraID: String? = nil
    /// The height at each opening or change of size, and 0 when it closed.
    var heights: [Int] { lock.withLock { changes } }
    func select(cameraID: String) {}
    func observeCameras(_ body: @escaping @Sendable () -> Void) {}
    private func note(_ height: Int) { if changes.last != height { changes.append(height) } }
    func start(
        profile: VideoProfile, onPicture: @escaping @Sendable (CVPixelBuffer, UInt64) -> Void,
        onEnd: @escaping @Sendable () -> Void
    ) throws {
        lock.withLock { self.onPicture = onPicture; note(profile.height) }
    }
    func stop() { lock.withLock { if onPicture != nil { note(0) }; onPicture = nil } }
    func deliver() throws {
        let deliver = lock.withLock { onPicture }
        try deliver?(blackPicture(.hd1080), hostMicroseconds())
    }
}

/// Stands in for macOS. Knows only what is held, and fails if two threads inject at once.
final class SharedMac: InputInjector, InputTargetEnvironment, @unchecked Sendable {
    private let lock = NSLock()
    private var held: [MacKey] = []
    private var moves = 0
    var heldKeys: Int { lock.withLock { held.count } }
    var moveCount: Int { lock.withLock { moves } }
    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {
        lock.withLock { moves += 1 }
    }
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int) {}
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {}
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) {
        lock.withLock { if isDown { held.append(key) } else { held.removeAll { $0 == key } } }
    }
    let isSwitchedOut = false
    let layout = ScreenLayout(screens: [CGRect(x: 0, y: 0, width: 1000, height: 800)])
    let monitors = [
        DeskMonitor(
            id: 1, isMain: true, x: 0, y: 0, width: 1000, height: 800, pixelWidth: 1000,
            pixelHeight: 800)
    ]
    let isPointerHeld = false
    func checkPointerHeld() -> Bool { false }
    let doubleClickInterval = 0.5
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<400 where !condition() { Thread.sleep(forTimeInterval: 0.005) }
    return condition()
}

final class SharedBoard: Pasteboard, @unchecked Sendable {
    private let lock = NSLock()
    private var count = 1
    private var text: Data?
    private var promised: Set<ClipboardFormat> = []
    private var provide: (@Sendable (ClipboardFormat) -> Data?)?
    let mayRead = true
    var changeCount: Int { lock.withLock { count } }
    func formats() -> Set<ClipboardFormat> {
        lock.withLock { promised.union(text == nil ? [] : [.text]) }
    }
    func read(_ format: ClipboardFormat) -> Data? { lock.withLock { format == .text ? text : nil } }
    func write(
        text: Data?, promised: Set<ClipboardFormat>,
        provide: @escaping @Sendable (ClipboardFormat) -> Data?
    ) -> Int {
        lock.withLock {
            count += 1
            (self.text, self.promised, self.provide) = (text, promised, provide)
            return count
        }
    }
    func clear(ifUnchangedSince change: Int) {
        lock.withLock { if count == change { count += 1; (text, promised) = (nil, []) } }
    }
    func copy(_ new: String) {
        lock.withLock { count += 1; (text, promised) = (Data(new.utf8), []) }
    }
    /// An app pastes on the main thread. `isDone` is signalled when it can go on.
    func paste(_ format: ClipboardFormat) -> DispatchSemaphore {
        let provide = lock.withLock { self.provide }, isDone = DispatchSemaphore(value: 0)
        DispatchQueue.main.async { _ = provide?(format); isDone.signal() }
        return isDone
    }
}

/// A Mac whose devices two computers may use.
private final class SharingMac {
    let capture = SharedCamera(), screen = SharedMac(), board = SharedBoard()
    let camera: LiveCamera, input: LiveInput, clipboard: LiveClipboard
    let server: ReceiverServer
    let identity: AppleOutputIdentity
    let keys: [ClientIdentity]

    init() throws {
        LiveCamera.warmUp
        identity = try AppleOutputIdentity.ephemeral()
        keys = [try ClientIdentity(), try ClientIdentity()]
        camera = LiveCamera(capture: capture)
        camera.setPermitted(true)
        input = LiveInput(injector: screen, environment: screen)
        input.isTapping = false
        input.setPermitted(true)
        clipboard = LiveClipboard(pasteboard: board)
        clipboard.setPermitted(true)
        server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity, clients: keys.map { ReceiverClient(spkiDigest: $0.digest) },
                tcpPort: 0, udpPort: 0
            ),
            sink: SilentOutput(), camera: camera, input: input, clipboard: clipboard
        )
        for _ in 0..<2 {
            Thread { [server] in
                while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) }
            }.start()
        }
    }
    deinit { server.cancel() }
}

private final class Computer {
    private let mac: SharingMac, key: ClientIdentity
    private let control: TLSClient
    private var session = Data()
    private var id = 2

    init(_ mac: SharingMac, _ index: Int) throws {
        (self.mac, key) = (mac, mac.keys[index])
        control = try TLSClient(
            port: mac.server.tcpPort(), identity: key, server: mac.identity.spkiDigest)
        try control.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152,"camera":true,"input":true,"clipboard":true}"#)
        let text = (try control.json()["result"] as! [String: Any])["session_id"] as! String
        session = Self.bytes(text)
        try control.request(#"{"v":1,"id":2,"type":"transport.bind","session_id":"\#(text)","udp_port":49152}"#)
        _ = try control.json()
    }

    private static func bytes(_ text: String) -> Data {
        Data(stride(from: 0, to: text.count, by: 2).map {
            UInt8(text.dropFirst($0).prefix(2), radix: 16)!
        })
    }
    func ask(_ type: String, _ fields: String) throws -> [String: Any] {
        id += 1
        try control.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        let message = try control.json()
        return try #require(message["result"] as? [String: Any], "\(message)")
    }
    /// Starts the stream and opens its connection.
    private func connect(_ magic: String, _ direction: String, _ open: String) throws -> (Int, TLSClient) {
        let stream = try ask("stream.open", open)["stream_id"] as! Int
        let token = try ask("stream.start", #","stream_id":\#(stream),"direction":"\#(direction)""#)["attach_token"] as! String
        let tls = try TLSClient(port: mac.server.tcpPort(), identity: key, server: mac.identity.spkiDigest)
        try tls.send(Data(magic.utf8) + session + Data([0, 0, 0, UInt8(stream)]) + Self.bytes(token))
        return (stream, tls)
    }
    func camera(_ width: Int, _ height: Int) throws -> (stream: Int, video: TLSClient) {
        try connect("GMV1", "apple_to_win", #","kind":"video","direction":"apple_to_win","profile":{"codec":"h264","width":\#(width),"height":\#(height),"frames_per_second":30}"#)
    }
    func mouse() throws -> Mouse { Mouse(tls: try connect("GMI2", "both", #","kind":"input""#).1) }
    /// Both first offers are through.
    func clipboard() throws -> Clipboard {
        let wire = Clipboard(tls: try connect("GMC1", "both", #","kind":"clipboard""#).1)
        _ = try wire.next()
        try wire.send(.offer(change: 0, seen: 0, []))
        return wire
    }
    func leave() throws { _ = try ask("session.close", #","reason":"done""#) }
}

private final class Mouse {
    private let tls: TLSClient
    private var codec = InputMessageCodec()
    init(tls: TLSClient) { self.tls = tls }
    func send(_ control: UInt32, _ event: InputEvent) throws {
        try tls.send(codec.encode(InputMessage(control: control, event: event)))
    }
    /// The next event that is neither about the desk nor `alive`.
    func next() throws -> InputEvent {
        while true {
            let data = Data(try tls.read(InputMessageCodec.messageBytes))
            if InputMessageCodec.isDeskMessage(data) { _ = try codec.decodeDesk(data); continue }
            let event = try codec.decode(data).event
            if case .alive = event { continue }
            return event
        }
    }
    func enter(_ control: UInt32) throws -> InputEvent {
        try send(control, .enter(.left, monitor: 1, position: 0))
        return try next()
    }
}

private struct Clipboard {
    let tls: TLSClient
    func send(_ message: ClipboardMessage) throws { try tls.send(message.encoded()) }
    func next() throws -> ClipboardMessage {
        let header = try ClipboardHeader(Data(tls.read(ClipboardLimits.headerBytes)))
        let payload = header.payloadBytes == 0 ? Data() : Data(try tls.read(header.payloadBytes))
        return try ClipboardMessage(header, payload: payload)
    }
}

private func readFrame(_ video: TLSClient) throws {
    let header = try video.read(24)
    #expect(Array(header[0..<4]) == Array("GMVF".utf8))
    _ = try video.read(header[8..<12].reduce(0) { $0 << 8 | Int($1) })
}

@Test(.needsEncoder) func twoComputersShareOneCamera() throws {
    let mac = try SharingMac()
    let one = try Computer(mac, 0), two = try Computer(mac, 1)
    let small = try one.camera(1_280, 720)
    try readFrame(small.video)  // Black, at once.
    #expect(eventually { mac.capture.heights == [720] })
    let large = try two.camera(1_920, 1_080)
    try readFrame(large.video)
    #expect(eventually { mac.capture.heights == [720, 1_080] })
    for _ in 0..<10 {
        try mac.capture.deliver()
        try readFrame(small.video)
        try readFrame(large.video)
    }

    // One leaving does not stop the other, nor make the picture smaller for a moment.
    _ = try two.ask("stream.stop", #","stream_id":\#(large.stream)"#)
    for _ in 0..<3 {
        try mac.capture.deliver()
        try readFrame(small.video)
    }
    #expect(mac.capture.heights == [720, 1_080] && mac.camera.status.isLive)
    try one.leave()
    #expect(eventually { mac.capture.heights == [720, 1_080, 0] })
    #expect(!mac.camera.status.isLive)
}

@Test(.needsEncoder) func whoControlsThisMacIsDecidedAtEachEntry() throws {
    let mac = try SharingMac()
    let one = try Computer(mac, 0), two = try Computer(mac, 1)
    let first = try one.mouse(), second = try two.mouse()  // Both stay connected.
    #expect(try first.enter(1) == .accept)
    try first.send(1, .key(usagePage: 7, usage: 0x04, isDown: true))
    #expect(eventually { mac.screen.heldKeys == 1 })

    #expect(try second.enter(1) == .refuse(.busy))
    let moves = mac.screen.moveCount
    try second.send(1, .move(InputTotals(x: 50)))
    #expect(try second.enter(3) == .refuse(.busy))
    // The second changed nothing, and the first still has control.
    #expect(mac.screen.moveCount == moves && mac.screen.heldKeys == 1)
    try first.send(1, .alive(microseconds: 5))
    #expect(try first.next() == .aliveReply(microseconds: 5))

    try first.send(1, .leave(.shortcut))
    #expect(eventually { !mac.input.status.isControlling })
    #expect(mac.screen.heldKeys == 0)
    #expect(try second.enter(5) == .accept)
    #expect(try first.enter(3) == .refuse(.busy))

    // Losing the one in control lets the other in, with nothing held.
    try second.send(5, .key(usagePage: 7, usage: 0x05, isDown: true))
    #expect(eventually { mac.screen.heldKeys == 1 })
    try two.leave()
    #expect(eventually { mac.screen.heldKeys == 0 && !mac.input.status.isControlling })
    #expect(try first.enter(5) == .accept)
}

@Test(.needsEncoder) func severalComputersShareOneClipboard() throws {
    let mac = try SharingMac()
    let one = try Computer(mac, 0), two = try Computer(mac, 1)
    let first = try one.clipboard(), second = try two.clipboard()

    // A copy on the Mac reaches both, and both can fetch it.
    mac.board.copy("from the Mac")
    for wire in [first, second] {
        #expect(try wire.next() == .offer(change: 1, seen: 1, [.text]))
        try wire.send(.request(change: 1, .text, onlyIfSmall: true))
        #expect(try wire.next() == .data(change: 1, .text, Data("from the Mac".utf8), isLast: true))
    }

    // A copy on one computer reaches the Mac, which doesn't pass it on.
    try first.send(.offer(change: 2, seen: 2, [.text, .png]))
    #expect(try first.next() == .request(change: 2, .text, onlyIfSmall: true))
    try first.send(.data(change: 2, .text, Data("from one".utf8), isLast: true))
    #expect(eventually { mac.board.read(.text) == Data("from one".utf8) })
    // The other one leaving takes nothing away.
    _ = try two.camera(1_280, 720)
    try second.send(.offer(change: 1, seen: 2, []))
    Thread.sleep(forTimeInterval: 0.6)
    #expect(mac.board.formats() == [.text, .png])

    // Two copies with the same number: the lower key wins, whatever comes first.
    let isFirstLower = mac.keys[0].digest.lexicographicallyPrecedes(mac.keys[1].digest)
    let (lower, higher) = isFirstLower ? (first, second) : (second, first)
    try higher.send(.offer(change: 3, seen: 3, [.png]))
    #expect(eventually { mac.board.formats() == [.png] })
    try lower.send(.offer(change: 3, seen: 3, [.text]))
    #expect(try lower.next() == .request(change: 3, .text, onlyIfSmall: true))
    try lower.send(.data(change: 3, .text, Data("wins".utf8), isLast: true))
    #expect(eventually { mac.board.read(.text) == Data("wins".utf8) })

    // A paste goes to the computer that has the copy, and doesn't wait once that has left.
    try second.send(.offer(change: 4, seen: 4, [.png]))
    #expect(eventually { mac.board.formats() == [.png] })
    let pasted = mac.board.paste(.png)
    #expect(try second.next() == .request(change: 4, .png, onlyIfSmall: false))
    try two.leave()
    #expect(pasted.wait(timeout: .now() + 2) == .success)
    #expect(eventually { mac.board.formats().isEmpty })
    // Nobody copied that, so the first is offered only what comes next.
    mac.board.copy("again")
    #expect(try first.next() == .offer(change: 5, seen: 5, [.text]))
}
