import Foundation
import GhostMediaAppleCore
import GhostMediaProtocolBridge
import GhostMediaVideo

/// Sends this Mac's camera to every session that has started it: it applies the owner's
/// permission, matches video connections to their streams, and keeps the camera open only while
/// one is attached. The camera is opened once, at the largest size in use. Each session has an
/// encoder of its own, so that a slow network holds up nobody else. Safe to call from any thread.
public final class LiveCamera: @unchecked Sendable {
    /// The first encoder in a process makes macOS look up every camera, which was seen to take
    /// 0.6 s. Doing it early keeps that out of the client's wait for a picture.
    static let warmUp: Void = { _ = try? VideoEncoder(profile: .hd720) { _ in } }()

    private struct Stream {
        var ticket: StreamTicket
        let profile: VideoProfile
        var sender: VideoSender?
    }

    private let capture: any CameraCapture
    /// Opens and closes the device, so that no caller waits for it.
    private let queue = DispatchQueue(label: "GhostMedia.LiveCamera", qos: .userInitiated)
    private let lock = NSLock()

    private var openProfile: VideoProfile?  // Confined to queue. Nil while closed.

    // Guarded by lock.
    private var permitted = false
    private var grants = 0
    private var streams: [Data: Stream] = [:]  // Those that were started, by session.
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
                isAllowed: permitted, isLive: !senders.isEmpty,
                cameras: cameras.map { .init(id: $0.id, name: $0.name) }, selectedID: selectedID
            )
        }
    }
    /// Totals for the video connections that are open now. Nil when there is none.
    var statistics: VideoSender.Statistics? {
        let all = lock.withLock { senders }.map(\.statistics)
        guard var total = all.first else { return nil }
        for one in all.dropFirst() {
            total.sentFrames += one.sentFrames
            total.skippedPictures += one.skippedPictures
            total.sentBytes += one.sentBytes
        }
        return total
    }

    private var senders: [VideoSender] { streams.values.compactMap(\.sender) }  // Needs the lock.
    public var isPermitted: Bool { lock.withLock { permitted } }
    /// How many times permission has changed from refused to allowed.
    var grantCount: Int { lock.withLock { grants } }
    /// False once the stream has ended for any reason except a lost video connection, which
    /// the client repairs with another start.
    func isRunning(for sessionID: Data) -> Bool { lock.withLock { streams[sessionID] != nil } }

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
        open()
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
        let ticket = StreamTicket(sessionID: sessionID, streamID: streamID)
        let replaced = try lock.withLock { () -> VideoSender? in
            guard permitted else { throw CameraCaptureError.notPermitted }
            defer { streams[sessionID] = Stream(ticket: ticket, profile: profile) }
            return streams[sessionID]?.sender
        }
        replaced?.cancel()
        closeIfIdle()
        return ticket.token
    }

    /// Serves one video connection that came in, until it ends. A wrong attach returns at once.
    /// Dropping the connection closes it.
    func attach(_ connection: SecureConnection) {
        guard let bytes = try? connection.read(count: ProtocolCore.videoAttachLength),
              let attach = try? ProtocolCore.parseVideoAttach(bytes)
        else { return }
        serve(connection, as: attach)
    }

    /// The same for one that this Mac opened. `attach` has the token that `start` returned here,
    /// not the one that the other computer wanted to see.
    func serve(_ connection: SecureConnection, as attach: VideoAttach) {
        guard let profile = consume(attach),
              (try? connection.setLowLatency()) != nil,
              let created = try? VideoSender(profile: profile, send: connection.tls.sendAll)
        else { return }
        // The stream may have stopped or started again meanwhile.
        let isCurrent = lock.withLock { () -> Bool in
            guard let stream = streams[attach.sessionID], stream.ticket.isUsed,
                  stream.sender == nil, permitted,
                  stream.ticket.matches(
                      sessionID: attach.sessionID, streamID: attach.streamID
                  ) else { return false }
            streams[attach.sessionID]?.sender = created
            return true
        }
        guard isCurrent else { return }
        notify()
        open()
        created.run()
        lock.withLock {
            if streams[attach.sessionID]?.sender === created {
                streams[attach.sessionID]?.sender = nil
            }
        }
        closeIfIdle()
    }

    func requestKeyframe(for sessionID: Data) {
        lock.withLock { streams[sessionID]?.sender }?.requestKeyframe()
    }

    /// Ends the session's stream and its connection. After the last one the camera closes.
    func stop(for sessionID: Data) {
        guard let ending = lock.withLock({ streams.removeValue(forKey: sessionID) }) else { return }
        ending.sender?.cancel()
        closeIfIdle()
    }

    /// Ends them all.
    func stop() {
        let ending = lock.withLock { () -> [VideoSender] in
            defer { streams = [:] }
            return senders
        }
        ending.forEach { $0.cancel() }
        closeIfIdle()
    }

    private func consume(_ attach: VideoAttach) -> VideoProfile? {
        lock.withLock {
            guard streams[attach.sessionID]?.ticket.use(
                sessionID: attach.sessionID, streamID: attach.streamID, token: attach.token
            ) ?? false else { return nil }
            return streams[attach.sessionID]?.profile
        }
    }

    /// Opens the camera for those attached, or makes it larger. It never becomes smaller while
    /// open, because the others would see it stop for a moment.
    private func open() {
        queue.async { [self] in
            let wanted = lock.withLock { streams.values.filter { $0.sender != nil }.map(\.profile) }
            guard !wanted.isEmpty else { return }
            let profile = (wanted + [openProfile].compactMap { $0 }).max { $0.height < $1.height }!
            do {
                try capture.start(
                    profile: profile,
                    onPicture: { [weak self] picture, time in
                        guard let self else { return }
                        for sender in lock.withLock({ senders }) { sender.submit(picture, time: time) }
                    },
                    onEnd: { [weak self] in self?.stop() }
                )
                openProfile = profile
            } catch {
                openProfile = nil
                stop()
            }
        }
    }

    private func closeIfIdle() {
        queue.async { [self] in
            guard lock.withLock({ senders.isEmpty }) else { return }
            capture.stop()
            openProfile = nil
        }
        notify()
    }

    private func notify() { lock.withLock { onChange }() }
}
