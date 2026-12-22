import Foundation
import GhostMediaAudio
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

private final class FakeCapture: MicrophoneCapture, @unchecked Sendable {
    private let lock = NSLock()
    private var handler: (@Sendable (UnsafeBufferPointer<Float>, Int) -> Void)?
    private var last: (@Sendable (UnsafeBufferPointer<Float>, Int) -> Void)?
    private var failure: MicrophoneCaptureError?
    var isOpen: Bool { lock.withLock { handler != nil } }
    private var delay = 0.0
    func openSlowly(_ seconds: Double) { lock.withLock { delay = seconds } }
    func fail(_ error: MicrophoneCaptureError?) { lock.withLock { failure = error } }
    func start(onSamples: @escaping @Sendable (UnsafeBufferPointer<Float>, Int) -> Void) throws {
        Thread.sleep(forTimeInterval: lock.withLock { delay })
        try lock.withLock {
            if let failure { throw failure }
            handler = onSamples
            last = onSamples
        }
    }
    func stop() { lock.withLock { handler = nil } }
    /// Also calls a handler that was stopped, as a callback already in flight would.
    func speak(frames: Int = 240, lost: Int = 0) {
        let handler = lock.withLock { last }
        [Float](repeating: 0.5, count: frames).withUnsafeBufferPointer { handler?($0, lost) }
    }
    func waitUntilClosed() -> Bool {
        for _ in 0..<200 where isOpen { Thread.sleep(forTimeInterval: 0.005) }
        return !isOpen
    }
}

private final class Sent: @unchecked Sendable {
    private let lock = NSLock()
    private var values: [UInt64] = []
    func add(_ packet: MicrophonePacket) { lock.withLock { values.append(packet.timestamp) } }
    var timestamps: [UInt64] { lock.withLock { values } }
}

@Test
func withdrawingPermissionStopsAudioAtOnceAndClosesTheDevice() throws {
    let capture = FakeCapture(), sent = Sent()
    let microphone = LiveMicrophone(capture: capture)
    #expect(throws: MicrophoneCaptureError.notAuthorized) { try microphone.start(deliver: sent.add) }
    #expect(!capture.isOpen)
    microphone.setPermitted(true)
    let first = try microphone.start(deliver: sent.add)
    #expect(try microphone.start(deliver: sent.add) == first)
    capture.speak()
    #expect(sent.timestamps == [first])
    microphone.setPermitted(false)
    capture.speak()
    #expect(sent.timestamps == [first] && !microphone.isRunning)
    #expect(capture.waitUntilClosed())
}

@Test
func theOutputIsQuietWhileTheDeviceOpensAndCloses() throws {
    final class Log: @unchecked Sendable {
        private let lock = NSLock()
        private var values: [String] = []
        func add(_ value: String) { lock.withLock { values.append(value) } }
        var all: [String] { lock.withLock { values } }
    }
    let capture = FakeCapture(), log = Log()
    let microphone = LiveMicrophone(capture: capture)
    capture.openSlowly(0.4)
    microphone.observeDeviceChange { log.add("\($0 ? "quiet" : "audible"), open: \(capture.isOpen)") }
    microphone.setPermitted(true)
    microphone.stop()  // Not open, so nothing to fade.
    _ = try microphone.start { _ in }
    for _ in 0..<200 where log.all.count < 2 { Thread.sleep(forTimeInterval: 0.005) }
    #expect(log.all == ["quiet, open: false", "audible, open: true"])
    microphone.stop()
    microphone.stop()
    for _ in 0..<200 where log.all.count < 4 { Thread.sleep(forTimeInterval: 0.005) }
    #expect(log.all.dropFirst(2) == ["quiet, open: true", "audible, open: false"])
}

@Test
func eachRecordingStartsLaterThanEverythingSent() throws {
    let capture = FakeCapture(), sent = Sent()
    let microphone = LiveMicrophone(capture: capture)
    microphone.setPermitted(true)
    for _ in 0..<3 {
        let latest = sent.timestamps.last
        let first = try microphone.start(deliver: sent.add)
        #expect(latest.map { first > $0 } ?? true)
        capture.speak(frames: 700)
        #expect(sent.timestamps.suffix(2) == [first, first + 240])
        microphone.stop()
    }
    #expect(capture.waitUntilClosed())
}

@Test
func mutingSendsNothingButKeepsTheRecordingAndItsTimeline() throws {
    let capture = FakeCapture(), sent = Sent()
    let microphone = LiveMicrophone(capture: capture)
    microphone.setPermitted(true)
    microphone.setMuted(true)
    let first = try microphone.start(deliver: sent.add)
    capture.speak(frames: 480)
    #expect(sent.timestamps.isEmpty && microphone.isRunning && microphone.status.isMuted)
    microphone.setMuted(false)
    capture.speak(lost: 240)
    #expect(sent.timestamps == [first + 720])
}

@Test
func aDeviceThatFailsToOpenIsNotRunning() throws {
    let capture = FakeCapture(), sent = Sent()
    let microphone = LiveMicrophone(capture: capture)
    microphone.setPermitted(true)
    capture.fail(.unavailable(operation: "test", status: -1))
    #expect(throws: MicrophoneCaptureError.self) { try microphone.start(deliver: sent.add) }
    #expect(!microphone.isRunning && !microphone.status.isLive)
    capture.fail(nil)
    _ = try microphone.start(deliver: sent.add)
    #expect(microphone.isRunning)
}

@Test
func theClientHearsOfEachPermissionChangeInOrder() throws {
    let microphone = LiveMicrophone(capture: FakeCapture())
    var notices = MicrophoneNotices(grantCount: microphone.grantCount)
    var isStarted = false
    func next() -> [MicrophoneNotice] {
        notices.next(
            isStarted: isStarted, isRunning: microphone.isRunning,
            isPermitted: microphone.isPermitted, grantCount: microphone.grantCount
        )
    }
    #expect(next() == [])
    microphone.setPermitted(true)
    #expect(next() == [.permitted])
    microphone.setPermitted(true)
    #expect(next() == [])

    _ = try microphone.start { _ in }
    isStarted = true
    #expect(next() == [])
    microphone.setPermitted(false)
    microphone.setPermitted(true)
    #expect(next() == [.stopped(reason: "permission_withdrawn"), .permitted])

    _ = try microphone.start { _ in }
    microphone.setPermitted(false)
    #expect(next() == [.stopped(reason: "permission_withdrawn")])
    isStarted = false
    #expect(next() == [])
    microphone.setPermitted(true)
    #expect(next() == [.permitted])
}

@Test
func theNoticesAreValidProtocolMessages() throws {
    let permitted = Data(#"{"v":1,"type":"event.microphone.permitted"}"#.utf8)
    #expect(try ProtocolCore.parseControlMessage(permitted).kind == .eventMicrophonePermitted)
    let stopped = Data(
        #"{"v":1,"type":"event.stream.stopped","stream_id":2,"reason":"permission_withdrawn"}"#.utf8
    )
    #expect(try ProtocolCore.parseControlMessage(stopped).kind == .eventStreamStopped)
}
