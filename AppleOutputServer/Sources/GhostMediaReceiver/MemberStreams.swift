import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge

/// What this computer has for the others.
struct MemberDevices {
    /// Everything that `device.list` shows, as it is now.
    var list: () -> [MemberDevice] = { [] }
    var microphone: (any MicrophoneSource)?
}

/// Runs the streams of one session between members. The channel's thread owns it: create it,
/// give it its channel, and call `run`.
///
/// The rules of docs/14 have already checked every request that arrives here: its route, its
/// order and its stream. What is left is whether the device works.
final class MemberStreams: MemberHandler {
    enum Event: Equatable {
        case ready
        case groupChanged
        case devicesChanged
        /// Sound from the other computer has begun or ended here.
        case playing(streamID: UInt32)
        case silent(streamID: UInt32)
        /// Audio that this end sends has begun or ended. An app may still want to send, and then
        /// has to open a stream again.
        case sending(streamID: UInt32, DeviceKind)
        case stoppedSending(streamID: UInt32)
        /// The other end did not take the sound that this one offered.
        case refused(code: String, isRetryable: Bool)
    }

    private struct Stream {
        let kind: DeviceKind
        let isSentHere: Bool
        var isStarted = false
        var hasProvedPath = false
        var firstMediaTimestamp: UInt64 = 0
    }

    private static let pollMilliseconds: UInt32 = 20

    private(set) var media: MemberMedia?
    private var channel: MemberChannel!
    private let ownSPKIDigest: Data
    private let socket: UDPSocket
    private let hub: MediaHub
    private let devices: MemberDevices
    private let onEvent: (Event) -> Void
    private let mediaTiming: MemberMedia.Timing
    private var streams: [UInt32: Stream] = [:]

    init(
        identity: AppleOutputIdentity, socket: UDPSocket, hub: MediaHub, devices: MemberDevices,
        mediaTiming: MemberMedia.Timing = .init(), onEvent: @escaping (Event) -> Void = { _ in }
    ) {
        ownSPKIDigest = identity.spkiDigest
        (self.socket, self.hub, self.devices) = (socket, hub, devices)
        (self.mediaTiming, self.onEvent) = (mediaTiming, onEvent)
    }

    /// Serves the session until it ends, and returns why. Throws if it failed. `each` runs
    /// between the messages, for what the owner wants to do on this thread.
    func run(_ channel: MemberChannel, each: (MemberChannel) throws -> Void = { _ in }) throws -> String {
        self.channel = channel
        defer { finish() }
        while try channel.work(waitingUpTo: Self.pollMilliseconds) {
            try advance()
            try each(channel)
        }
        return channel.endReason
    }

    private func finish() {
        for id in streams.keys { end(id) }
        streams = [:]
        if let media { hub.remove(media) }
        media = nil
        channel = nil
    }

    // MARK: Sending sound

    /// Offers sound to a device of the other computer. `.sending` tells when `transmit` counts.
    /// Call it only while both ends have the same configuration.
    func openSound(from: UInt64, to: UInt64, playoutTargetMilliseconds: UInt32, firstMediaTimestamp: UInt64) {
        var open = MemberMessage.request(.streamOpen)
        (open.streamKind, open.fromDevice, open.toDevice) = (.sound, from, to)
        open.setAudioProfile(Self.soundProfile)
        open.playoutTargetMilliseconds = playoutTargetMilliseconds
        channel.request(open) { [unowned self] opened in
            guard opened.form == .result else {
                return onEvent(.refused(code: opened.errorCode, isRetryable: opened.isRetryable))
            }
            // A new configuration may have ended it before the answer came.
            guard channel.stream(opened.streamID) != nil else { return }
            var stream = Stream(kind: .sound, isSentHere: true)
            stream.firstMediaTimestamp = firstMediaTimestamp
            streams[opened.streamID] = stream
            try media?.send(.transmit(
                streamID: opened.streamID, kind: .sound, epoch: keys(opened.streamID, 1, isSentHere: true)))
        }
    }

    func closeStream(_ id: UInt32) {
        guard streams[id] != nil else { return }
        end(id)
        streams[id] = nil
        askToClose(id)
    }

    private func askToClose(_ id: UInt32) {
        var close = MemberMessage.request(.streamClose)
        close.streamID = id
        channel.request(close)
    }

    private func pathReady(_ id: UInt32) {
        guard var stream = streams[id], !stream.hasProvedPath else { return }
        stream.hasProvedPath = true
        streams[id] = stream
        guard stream.kind == .sound else { return }
        // Only now, because the other end begins to play with the start.
        var start = MemberMessage.request(.streamStart)
        (start.streamID, start.firstMediaTimestamp) = (id, stream.firstMediaTimestamp)
        channel.request(start) { [unowned self] started in
            guard streams[id] != nil else { return }
            guard started.form == .result else {
                closeStream(id)
                return onEvent(.refused(code: started.errorCode, isRetryable: started.isRetryable))
            }
            streams[id]!.isStarted = true
            media?.send(.start(streamID: id, firstMediaTimestamp: nil))
            onEvent(.sending(streamID: id, .sound))
        }
    }

    private func rekey(_ id: UInt32) {
        guard let epoch = channel.stream(id)?.keyEpoch else { return }
        var rekey = MemberMessage.request(.streamRekey)
        (rekey.streamID, rekey.keyEpoch) = (id, epoch + 1)
        channel.request(rekey) { [unowned self] answer in
            // Without an answer the media asks again after a while.
            guard answer.form == .result, streams[id] != nil else { return }
            try media?.send(.install(streamID: id, epoch: keys(id, epoch + 1, isSentHere: true)))
        }
    }

    // MARK: Between the messages

    private func advance() throws {
        if let failure = media?.failureDescription { throw ReceiverError.mediaWorkerFailed(failure) }
        for event in media?.takeEvents() ?? [] {
            switch event {
            case .pathReady(let id, _): pathReady(id)
            case .pathLost(let id): try lose(id, reason: "path_lost")
            case .rekeyDue(let id): rekey(id)
            }
        }
        // The device can end on its own, or macOS can take away the permission.
        if let microphone = devices.microphone, !microphone.isRunning(for: channel.sessionID) {
            for (id, stream) in streams where stream.kind == .microphone && stream.isStarted {
                try lose(id, reason: microphone.isPermitted ? "capture_ended" : "permission_withdrawn")
            }
        }
    }

    /// Something that this end sends has stopped, and the other end has to know.
    private func lose(_ id: UInt32, reason: String) throws {
        guard let stream = streams[id] else { return }
        if stream.kind == .sound { return closeStream(id) }
        end(id)
        guard stream.isStarted else { return }
        var stopped = MemberMessage.event(.streamStopped)
        stopped.streamID = id
        try stopped.setReason(reason)
        try channel.tell(stopped)
    }

    /// Ends the media at once. The stream may be started again unless it is closed.
    private func end(_ id: UInt32, closes: Bool = false) {
        guard let stream = streams[id] else { return }
        if stream.kind == .microphone { devices.microphone?.stop(for: channel.sessionID) }
        media?.send(closes ? .close(streamID: id) : .stop(streamID: id))
        streams[id]!.isStarted = false
        guard stream.isStarted else { return }
        onEvent(stream.isSentHere ? .stoppedSending(streamID: id) : .silent(streamID: id))
    }

    // MARK: MemberHandler

    func isReady() {
        let media = MemberMedia(
            socket: socket, mixer: hub.mixer, peerHost: channel.connection.host, peerPort: channel.peerUDPPort,
            sessionID: channel.sessionID, isOpener: channel.isOpener, timing: mediaTiming)
        self.media = media
        hub.add(media)
        onEvent(.ready)
    }

    func groupChanged() { onEvent(.groupChanged) }

    func ended(_ lost: [MemberSession.Stream]) {
        for stream in lost {
            end(stream.id, closes: true)
            streams[stream.id] = nil
        }
    }

    func received(event: MemberMessage) {
        switch event.kind {
        case .deviceChanged: onEvent(.devicesChanged)
        case .streamStopped: end(event.streamID)
        default: break
        }
    }

    func received(request: MemberMessage) throws {
        let id = request.streamID
        switch request.kind {
        case .deviceList:
            var answer = MemberMessage.result(.deviceList)
            try answer.setDevices(from: devices.list(), after: request.after)
            try channel.answer(answer)
        case .streamOpen: try open(request)
        case .streamStart: try start(request)
        case .streamStop:
            end(id)
            try channel.answer(.result(.streamStop))
        case .streamClose:
            end(id, closes: true)
            streams[id] = nil
            try channel.answer(.result(.streamClose))
        case .streamRekey:
            try channel.answer(.result(.streamRekey)) { [unowned self] id in
                try media?.send(.install(streamID: id, epoch: keys(id, request.keyEpoch, isSentHere: false)))
            }
        default: try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
        }
    }

    private func isWorking(_ id: UInt64, _ kind: DeviceKind, _ part: MemberDevice.Part) -> Bool {
        devices.list().contains { $0.id == id && $0.kind == kind && $0.part == part && $0.state == .ready }
    }

    private func open(_ request: MemberMessage) throws {
        switch request.streamKind {
        case .sound where isWorking(request.toDevice, .sound, .uses):
            guard request.audioProfile == Self.soundProfile else { return try channel.refuse("UNSUPPORTED_PROFILE") }
            try channel.answer(.result(.streamOpen)) { [unowned self] id in
                streams[id] = Stream(kind: .sound, isSentHere: false)
                try media?.send(.receive(
                    streamID: id, epoch: keys(id, 1, isSentHere: false),
                    playoutTargetMilliseconds: request.playoutTargetMilliseconds))
            }
        case .microphone where devices.microphone != nil && isWorking(request.fromDevice, .microphone, .provides):
            guard request.audioProfile == Self.microphoneProfile else {
                return try channel.refuse("UNSUPPORTED_PROFILE")
            }
            // The capture belongs to the session, so it can feed only one stream.
            guard !streams.values.contains(where: { $0.kind == .microphone }) else {
                return try channel.refuse("RESOURCE_BUSY", isRetryable: true)
            }
            try channel.answer(.result(.streamOpen)) { [unowned self] id in
                streams[id] = Stream(kind: .microphone, isSentHere: true)
                try media?.send(.transmit(streamID: id, kind: .microphone, epoch: keys(id, 1, isSentHere: true)))
            }
        default: try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
        }
    }

    private func start(_ request: MemberMessage) throws {
        let id = request.streamID
        guard let stream = streams[id] else { return try channel.refuse("NOT_FOUND") }
        var answer = MemberMessage.result(.streamStart)
        if stream.kind == .microphone {
            guard let microphone = devices.microphone, let media else {
                return try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
            }
            do {
                answer.firstMediaTimestamp = try microphone.start(for: channel.sessionID) { [weak media] in
                    media?.transmit($0, on: id)
                }
            } catch {
                return try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
            }
        }
        media?.send(.start(streamID: id, firstMediaTimestamp: request.firstMediaTimestamp))
        streams[id]!.isStarted = true
        try channel.answer(answer)
        // The answer may have found the stream gone.
        guard channel.stream(id)?.isStarted == true else { return end(id, closes: true) }
        onEvent(stream.isSentHere ? .sending(streamID: id, stream.kind) : .playing(streamID: id))
    }

    // MARK: Keys and formats

    private func keys(_ id: UInt32, _ epoch: UInt32, isSentHere: Bool) throws -> MediaEpoch {
        let own = ownSPKIDigest, peer = channel.connection.peerSPKIDigest
        let audio: MediaDirection = isSentHere == channel.isOpener ? .windowsToApple : .appleToWindows
        let other: MediaDirection = audio == .windowsToApple ? .appleToWindows : .windowsToApple
        func derive(_ direction: MediaDirection, isFromHere: Bool) throws -> DirectionalKeys {
            try ProtocolCore.splitExporterOutput(channel.connection.tls.exporter(
                context: ProtocolCore.memberExporterContext(ExporterContextInput(
                    sessionID: channel.sessionID, streamID: id, direction: direction, keyEpoch: epoch,
                    senderSPKIDigest: isFromHere ? own : peer, receiverSPKIDigest: isFromHere ? peer : own))))
        }
        return try MediaEpoch(
            epoch: epoch, forward: derive(audio, isFromHere: isSentHere),
            reverse: derive(other, isFromHere: !isSentHere))
    }

    static let soundProfile = AudioProfile(
        codec: .pcmS16LE, sampleRateHz: 48_000, channels: 2, framesPerPacket: 240, channelLayout: .stereo,
        packetIntervalMicroseconds: 5_000, payloadBytes: 960)
    static let microphoneProfile = AudioProfile(
        codec: .pcmS16LE, sampleRateHz: 48_000, channels: 1, framesPerPacket: 240, channelLayout: .mono,
        packetIntervalMicroseconds: 5_000, payloadBytes: 480)
}
