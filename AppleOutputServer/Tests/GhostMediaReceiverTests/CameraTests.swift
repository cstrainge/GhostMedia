import CoreVideo
import Foundation
import GhostMediaAppleSecurity
import GhostMediaVideo
import Testing

@testable import GhostMediaReceiver

private final class FakeCamera: CameraCapture, @unchecked Sendable {
    private let lock = NSLock()
    private var onPicture: (@Sendable (CVPixelBuffer, UInt64) -> Void)?
    private var onEnd: (@Sendable () -> Void)?
    private var available = true
    var isAvailable: Bool {
        get { lock.withLock { available } }
        set { lock.withLock { available = newValue } }
    }
    var isOpen: Bool { lock.withLock { onPicture != nil } }
    let cameras = [CameraChoice(id: "a", name: "A")]
    let selectedCameraID: String? = "a"
    func select(cameraID: String) {}
    func observeCameras(_ body: @escaping @Sendable () -> Void) {}
    func start(
        profile: VideoProfile, onPicture: @escaping @Sendable (CVPixelBuffer, UInt64) -> Void,
        onEnd: @escaping @Sendable () -> Void
    ) throws {
        lock.withLock { (self.onPicture, self.onEnd) = (onPicture, onEnd) }
    }
    func stop() { lock.withLock { (onPicture, onEnd) = (nil, nil) } }
    func deliver() throws {
        let deliver = lock.withLock { onPicture }
        try deliver?(blackPicture(.hd720), hostMicroseconds())
    }
    func unplug() { lock.withLock { onEnd }?() }
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<400 where !condition() { Thread.sleep(forTimeInterval: 0.005) }
    return condition()
}

/// A server on loopback with one session that has opened a 720p camera stream.
private final class Rig {
    let capture = FakeCamera()
    let camera: LiveCamera
    let server: ReceiverServer
    let control: TLSClient
    var streamID = 0
    private let identity: AppleOutputIdentity
    private let windows: ClientIdentity
    private let sessionID: [UInt8]
    private var id = 2

    init(permitted: Bool = true) throws {
        LiveCamera.warmUp  // The app has done this long before a client connects.
        identity = try AppleOutputIdentity.ephemeral()
        windows = try ClientIdentity()
        camera = LiveCamera(capture: capture)
        camera.setPermitted(permitted)
        let server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity, clientSPKIDigest: windows.digest, tcpPort: 0, udpPort: 0
            ),
            sink: SilentOutput(), camera: camera
        )
        self.server = server
        Thread { while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) } }.start()
        control = try TLSClient(
            port: server.tcpPort(), identity: windows, server: identity.spkiDigest
        )
        try control.request(#"{"v":1,"id":1,"type":"session.hello","role":"win-client","client_name":"PC","versions":[1],"udp_port":49152,"camera":true}"#)
        let hello = try control.json()["result"] as! [String: Any]
        #expect((hello["capabilities"] as! [String: Any])["camera"] as? Bool == true)
        let session = hello["session_id"] as! String
        sessionID = hexBytes(session)
        try control.request(#"{"v":1,"id":2,"type":"transport.bind","session_id":"\#(session)","udp_port":49152}"#)
        _ = try control.json()
    }

    deinit { server.cancel() }

    /// Returns the result or error, and any events that came first.
    func ask(_ type: String, _ fields: String = "") throws -> (reply: [String: Any], events: [[String: Any]]) {
        id += 1
        try control.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        var events: [[String: Any]] = []
        while true {
            let message = try control.json()
            if let result = message["result"] ?? message["error"] {
                return (result as! [String: Any], events)
            }
            events.append(message)
        }
    }
    func open() throws -> [String: Any] {
        let reply = try ask("stream.open", #","kind":"video","direction":"apple_to_win","profile":{"codec":"h264","width":1280,"height":720,"frames_per_second":30}"#).reply
        streamID = reply["stream_id"] as? Int ?? 0
        return reply
    }
    func onStream(_ type: String, _ more: String = "") throws -> (reply: [String: Any], events: [[String: Any]]) {
        try ask(type, #","stream_id":\#(streamID)\#(more)"#)
    }
    func start() throws -> (reply: [String: Any], events: [[String: Any]]) {
        try onStream("stream.start", #","direction":"apple_to_win""#)
    }
    func attach(token: String, stream: Int? = nil) throws -> TLSClient {
        let video = try TLSClient(port: server.tcpPort(), identity: windows, server: identity.spkiDigest)
        try video.send(Data("GMV1".utf8) + Data(sessionID) + Data([0, 0, 0, UInt8(stream ?? streamID)])
            + Data(hexBytes(token)))
        return video
    }
    func attach() throws -> TLSClient { try attach(token: start().reply["attach_token"] as! String) }
}

private func hexBytes(_ text: String) -> [UInt8] {
    stride(from: 0, to: text.count, by: 2).map {
        UInt8(text.dropFirst($0).prefix(2), radix: 16)!
    }
}

private func readFrame(_ video: TLSClient) throws -> (isKeyframe: Bool, time: UInt64, bytes: [UInt8]) {
    let header = try video.read(24)
    func number(_ range: Range<Int>) -> UInt64 { header[range].reduce(0) { $0 << 8 | UInt64($1) } }
    #expect(Array(header[0..<4]) == Array("GMVF".utf8) && number(12..<16) == 0)
    return (number(4..<8) == 1, number(16..<24), try video.read(Int(number(8..<12))))
}

@Test(.needsEncoder)
func cameraStreamsOnItsOwnConnection() throws {
    let rig = try Rig()
    #expect(try (rig.open()["profile"] as? [String: Any])?["width"] as? Int == 1_280)
    #expect(!rig.capture.isOpen)
    let video = try rig.attach()
    // Black at once, before the camera delivers anything.
    let first = try readFrame(video)
    #expect(first.isKeyframe && Array(first.bytes[0..<4]) == [0, 0, 0, 1])
    #expect(eventually { rig.capture.isOpen } && rig.camera.status.isLive)

    var last = first.time
    for i in 0..<20 {
        if i == 10 { #expect(try rig.onStream("camera.keyframe").reply["state"] as? String == "requested") }
        try rig.capture.deliver()
        let frame = try readFrame(video)
        #expect(frame.isKeyframe == (i == 10) && frame.time > last)
        last = frame.time
    }
    // The last picture again when the camera pauses.
    let paused = ContinuousClock.now
    let again = try readFrame(video)
    #expect(again.time > last && ContinuousClock.now - paused < .seconds(1.2))

    #expect(try rig.onStream("stream.stop").reply["state"] as? String == "stopped")
    #expect(eventually { !rig.capture.isOpen })
    #expect(throws: (any Error).self) { while true { _ = try readFrame(video) } }
    #expect(try rig.ask("ping", #","token":"x""#).events.isEmpty)
}

@Test(.needsEncoder)
func aTokenWorksOnceAndOnlyForItsStream() throws {
    let rig = try Rig()
    _ = try rig.open()
    let old = try rig.start().reply["attach_token"] as! String
    let token = try rig.start().reply["attach_token"] as! String
    #expect(old != token)
    func isRefused(_ token: String, stream: Int? = nil) throws -> Bool {
        let video = try rig.attach(token: token, stream: stream)
        return (try? readFrame(video)) == nil
    }
    #expect(try isRefused(old))
    #expect(try isRefused(String(repeating: "0", count: 64)))
    #expect(try isRefused(token, stream: rig.streamID + 1))
    #expect(!rig.capture.isOpen)
    let video = try rig.attach(token: token)
    _ = try readFrame(video)
    #expect(try isRefused(token))
    _ = try readFrame(video)  // The real one goes on.

    // A lost connection is repaired with a new start, which also ends an old connection.
    let second = try rig.attach()
    #expect(try readFrame(second).isKeyframe)
    #expect(throws: (any Error).self) { while true { _ = try readFrame(video) } }
}

@Test(.needsEncoder)
func onlyTheOwnerDecidesAboutTheCamera() throws {
    let rig = try Rig(permitted: false)
    #expect(try rig.open()["code"] as? String == "FORBIDDEN")
    rig.camera.setPermitted(true)
    #expect(try rig.ask("ping", #","token":"x""#).events.map { $0["type"] as? String } == ["event.camera.permitted"])
    _ = try rig.open()
    let video = try rig.attach()
    _ = try readFrame(video)
    #expect(eventually { rig.capture.isOpen })

    rig.camera.setPermitted(false)
    #expect(eventually { !rig.capture.isOpen })
    #expect(throws: (any Error).self) { while true { _ = try readFrame(video) } }
    let refused = try rig.start()
    #expect(refused.events.first?["reason"] as? String == "permission_withdrawn")
    #expect(refused.reply["code"] as? String == "FORBIDDEN")
}

@Test(.needsEncoder)
func aCameraThatEndsIsReported() throws {
    let rig = try Rig()
    _ = try rig.open()
    let video = try rig.attach()
    #expect(eventually { rig.capture.isOpen })
    rig.capture.isAvailable = false
    rig.capture.unplug()
    #expect(throws: (any Error).self) { while true { _ = try readFrame(video) } }
    let retry = try rig.start()
    #expect(retry.events.first?["reason"] as? String == "capture_ended")
    #expect(retry.reply["code"] as? String == "DEVICE_UNAVAILABLE")
    #expect(retry.reply["retryable"] as? Bool == true)
    rig.capture.isAvailable = true
    #expect(try readFrame(rig.attach()).isKeyframe)
}

@Test(.needsEncoder)
func aSlowNetworkSkipsPicturesInsteadOfQueueingThem() throws {
    final class Network: @unchecked Sendable {
        let gate = DispatchSemaphore(value: 0)
        private let lock = NSLock()
        private var sent: [Data] = []
        var frames: [Data] { lock.withLock { sent } }
        func send(_ data: Data) { lock.withLock { sent.append(data) }; gate.wait() }
    }
    let network = Network()
    let sender = try VideoSender(profile: .hd720, send: network.send)
    let thread = Thread { sender.run() }
    thread.start()
    #expect(eventually { network.frames.count == 1 })
    for _ in 0..<30 {  // One second of video while the first frame is stuck.
        sender.submit(try blackPicture(.hd720), time: hostMicroseconds())
        Thread.sleep(forTimeInterval: 0.005)
    }
    let stuckUntil = hostMicroseconds()
    #expect(sender.statistics == .init(sentFrames: 0, skippedPictures: 29, sentBytes: 0))
    for _ in 0..<2 { network.gate.signal() }
    #expect(eventually { network.frames.count == 2 })
    sender.submit(try blackPicture(.hd720), time: hostMicroseconds())
    #expect(eventually { network.frames.count == 3 })
    // Only one picture was waiting. The next is new, and needs no keyframe.
    let times = network.frames.map { $0[16..<24].reduce(UInt64(0)) { $0 << 8 | UInt64($1) } }
    #expect(times[1] < stuckUntil && times[2] >= stuckUntil)
    #expect(network.frames.map { $0[7] } == [1, 0, 0])
    sender.cancel()
    for _ in 0..<4 { network.gate.signal() }
    #expect(eventually { thread.isFinished })
}
