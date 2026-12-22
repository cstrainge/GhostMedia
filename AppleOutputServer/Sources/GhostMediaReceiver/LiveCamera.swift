import Foundation
import GhostMediaAppleCore
import GhostMediaProtocolBridge
import GhostMediaVideo

/// Sends this Mac's camera to one client: it applies the owner's permission, matches video
/// connections to the stream that was started, and keeps the camera open only while one is
/// attached. Safe to call from any thread.
public final class LiveCamera: @unchecked Sendable {
    static let tokenLifetime = Duration.seconds(5)

    /// The first encoder in a process makes macOS look up every camera, which was seen to take
    /// 0.6 s. Doing it early keeps that out of the client's wait for a picture.
    static let warmUp: Void = { _ = try? VideoEncoder(profile: .hd720) { _ in } }()

    private struct Stream {
        let sessionID: Data
        let id: UInt32
        let profile: VideoProfile
        var token: Data?  // Nil once used. Never log it.
        let expiry: ContinuousClock.Instant
    }

    private let capture: any CameraCapture
    /// Opens and closes the device, so that no caller waits for it.
    private let queue = DispatchQueue(label: "GhostMedia.LiveCamera", qos: .userInitiated)
    private let lock = NSLock()

    // Guarded by lock.
    private var permitted = false
    private var grants = 0
    private var stream: Stream?  // Nil unless started.
    private var sender: VideoSender?
    private var cameras: [CameraChoice] = []
    private var selectedID: String?
    private var onChange: @Sendable () -> Void = {}

    public init(capture: any CameraCapture) {
        self.capture = capture
        refreshCameras()
        capture.observeCameras { [weak self] in self?.refreshCameras() }
    }

    public var status: CameraStatus {
        lock.withLock {
            CameraStatus(
                isAllowed: permitted, isLive: sender != nil,
                cameras: cameras.map { .init(id: $0.id, name: $0.name) }, selectedID: selectedID
            )
        }
    }
    /// Totals for the current video connection. Nil when there is none.
    var statistics: VideoSender.Statistics? { lock.withLock { sender }?.statistics }
    public var isPermitted: Bool { lock.withLock { permitted } }
    /// How many times permission has changed from refused to allowed.
    var grantCount: Int { lock.withLock { grants } }
    /// False once the stream has ended for any reason except a lost video connection, which
    /// the client repairs with another start.
    var isRunning: Bool { lock.withLock { stream != nil } }

    /// `body` runs on whichever thread made the change.
    public func observe(_ body: @escaping @Sendable () -> Void) { lock.withLock { onChange = body } }

    public func setPermitted(_ isPermitted: Bool) {
        lock.withLock {
            if isPermitted, !permitted { grants += 1 }
            permitted = isPermitted
        }
        guard isPermitted else { return stop() }
        queue.async { Self.warmUp }
        notify()
    }

    public func select(cameraID: String) {
        capture.select(cameraID: cameraID)
        refreshCameras()
        if let current = lock.withLock({ sender }) { open(for: current) }
    }

    private func refreshCameras() {
        let found = capture.cameras
        let selected = capture.selectedCameraID
        lock.withLock { (cameras, selectedID) = (found, selected) }
        notify()
    }

    /// Begins a stream, or begins it again, and returns the token that its video connection
    /// must present. Any earlier token and connection end.
    func start(sessionID: Data, streamID: UInt32, profile: VideoProfile) throws -> Data {
        guard isPermitted else { throw CameraCaptureError.notPermitted }
        guard capture.isAvailable else { throw CameraCaptureError.unavailable }
        let token = Data((0..<32).map { _ in UInt8.random(in: .min ... .max) })
        let replaced = try lock.withLock { () -> VideoSender? in
            guard permitted else { throw CameraCaptureError.notPermitted }
            stream = Stream(
                sessionID: sessionID, id: streamID, profile: profile, token: token,
                expiry: .now + Self.tokenLifetime
            )
            defer { sender = nil }
            return sender
        }
        replaced?.cancel()
        closeIfIdle()
        return token
    }

    /// Serves one video connection until it ends. A wrong attach returns at once. Dropping
    /// the connection closes it.
    func attach(_ connection: SecureConnection) {
        guard let bytes = try? connection.read(count: ProtocolCore.videoAttachLength),
              let attach = try? ProtocolCore.parseVideoAttach(bytes),
              let profile = consume(attach),
              (try? connection.setLowLatency()) != nil,
              let created = try? VideoSender(profile: profile, send: connection.tls.sendAll)
        else { return }
        // The stream may have stopped or started again meanwhile.
        let isCurrent = lock.withLock { () -> Bool in
            guard let stream, stream.id == attach.streamID, stream.sessionID == attach.sessionID,
                  stream.token == nil, sender == nil, permitted else { return false }
            sender = created
            return true
        }
        guard isCurrent else { return }
        notify()
        open(for: created)
        created.run()
        lock.withLock { if sender === created { sender = nil } }
        closeIfIdle()
    }

    func requestKeyframe() { lock.withLock { sender }?.requestKeyframe() }

    /// Ends the stream and its connection. The camera closes right after.
    func stop() { end(nil) }

    private func consume(_ attach: VideoAttach) -> VideoProfile? {
        lock.withLock {
            guard let current = stream, let token = current.token, current.expiry > .now,
                  current.id == attach.streamID, current.sessionID == attach.sessionID,
                  Self.isEqual(token, attach.token) else { return nil }
            stream?.token = nil
            return current.profile
        }
    }

    /// Takes the same time wherever the values differ.
    private static func isEqual(_ a: Data, _ b: Data) -> Bool {
        a.count == b.count && zip(a, b).reduce(UInt8(0)) { $0 | ($1.0 ^ $1.1) } == 0
    }

    private func open(for current: VideoSender) {
        queue.async { [self] in
            guard let profile = lock.withLock({ sender === current ? stream?.profile : nil }) else {
                return
            }
            do {
                try capture.start(
                    profile: profile,
                    onPicture: { [weak current] in current?.submit($0, time: $1) },
                    onEnd: { [weak self, weak current] in if let current { self?.end(current) } }
                )
            } catch {
                end(current)
            }
        }
    }

    /// Ends the stream; with a sender, only if that one is still in use.
    private func end(_ expected: VideoSender?) {
        let ending = lock.withLock { () -> VideoSender? in
            guard expected == nil || sender === expected else { return nil }
            stream = nil
            defer { sender = nil }
            return sender
        }
        ending?.cancel()
        closeIfIdle()
    }

    private func closeIfIdle() {
        queue.async { [self] in
            if lock.withLock({ sender == nil }) { capture.stop() }
        }
        notify()
    }

    private func notify() { lock.withLock { onChange }() }
}
