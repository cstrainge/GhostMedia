import CoreGraphics
import CoreVideo
import Foundation
import GhostMediaAppleSecurity
@testable import GhostMediaInput
import GhostMediaProtocolBridge
import GhostMediaVideo
import Testing

@testable import GhostMediaReceiver

private final class SharedCamera: CameraCapture, @unchecked Sendable {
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
private final class SharedMac: InputInjector, InputTargetEnvironment, @unchecked Sendable {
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
    let isLocked = false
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

/// A Mac whose devices two computers may use.
private final class SharingMac {
    let capture = SharedCamera(), screen = SharedMac()
    let camera: LiveCamera, input: LiveInput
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
        server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity, clients: keys.map { ReceiverClient(spkiDigest: $0.digest) },
                tcpPort: 0, udpPort: 0
            ),
            sink: SilentOutput(), camera: camera, input: input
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
        try control.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152,"camera":true,"input":true}"#)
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

private func readFrame(_ video: TLSClient) throws {
    let header = try video.read(24)
    #expect(Array(header[0..<4]) == Array("GMVF".utf8))
    _ = try video.read(header[8..<12].reduce(0) { $0 << 8 | Int($1) })
}

@Test func twoComputersShareOneCamera() throws {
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

@Test func whoControlsThisMacIsDecidedAtEachEntry() throws {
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
