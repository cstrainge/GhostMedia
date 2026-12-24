import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaVideo

/// What this computer has for the others.
struct MemberDevices {
    /// Everything that `device.list` shows, as it is now.
    var list: () -> [MemberDevice] = { [] }
    /// What this computer calls itself. The user may change it at any time.
    var name: () -> String = ComputerName.current
    var microphone: (any MicrophoneSource)?
    var camera: LiveCamera?
    var clipboard: LiveClipboard?
    var input: LiveInput?
    var sound: (any SoundSource)?
    /// Opens another connection to the computer of this session. Only the end that opened the
    /// session needs it. Called on a thread of its own.
    var dial: (@Sendable () throws -> SecureConnection)?
    /// Whether the end that opened the session shares the clipboard and input on its own,
    /// wherever a route allows it, and asks again after a refusal. Either end sends its sound
    /// the same way.
    var keepsShared = false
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
        /// Everything that the other computer has now.
        case devices(MemberDeviceList)
        /// Sound from the other computer has begun or ended here.
        case playing(streamID: UInt32)
        case silent(streamID: UInt32)
        /// Audio or video that this end sends has begun or ended, or a shared clipboard or
        /// mouse. An app may still want to send, and then has to open a stream again.
        case sending(streamID: UInt32, DeviceKind)
        case stoppedSending(streamID: UInt32)
        /// The other end did not take the sound, clipboard or mouse that this one offered.
        case refused(DeviceKind, code: String, isRetryable: Bool)
    }

    private struct Stream {
        let kind: DeviceKind
        let isSentHere: Bool
        var isStarted = false
        var hasProvedPath = false
        var firstMediaTimestamp: UInt64 = 0
        var video: VideoProfile?
        /// The speakers that sound from here goes to.
        var speakers: UInt64 = 0
        /// Counts the connections that this end opened for it.
        var connection = 0
        var startAgainAt: ContinuousClock.Instant?
    }

    /// How long to wait before a lost connection is opened again.
    private static let retryInterval = Duration.seconds(2)

    /// How often to see whether a device came, went, or may be used now.
    private static let lookInterval = Duration.seconds(1)

    /// Tells the channel's thread which of the connections that this end opened are over.
    private final class Finished: @unchecked Sendable {
        private let lock = NSLock()
        private var all: [(id: UInt32, connection: Int)] = []
        func add(_ id: UInt32, _ connection: Int) { lock.withLock { all.append((id, connection)) } }
        func take() -> [(id: UInt32, connection: Int)] { lock.withLock { defer { all = [] }; return all } }
    }

    static let pollMilliseconds: UInt32 = 20

    private(set) var media: MemberMedia?
    private var channel: MemberChannel!
    private let ownSPKIDigest: Data
    private let ownKey: Data
    private let finished = Finished()
    private let hub: MediaHub
    private let devices: MemberDevices
    private let onEvent: (Event) -> Void
    private let mediaTiming: MemberMedia.Timing
    private var streams: [UInt32: Stream] = [:]
    /// What the other end knows about the devices here. Nil until it asks.
    private var listed: MemberDeviceList?
    private var nextLook = ContinuousClock.now
    /// The other end's list is due, or being read.
    private var readsDevicesAt: ContinuousClock.Instant?
    private var isReadingDevices = false
    private var asking: Set<DeviceKind> = []
    private var asksAgainAt: [DeviceKind: ContinuousClock.Instant] = [:]
    /// The same for sound, by the other computer's speakers.
    private var offering: Set<UInt64> = []
    private var offersAgainAt: [UInt64: ContinuousClock.Instant] = [:]

    init(
        identity: AppleOutputIdentity, hub: MediaHub, devices: MemberDevices,
        mediaTiming: MemberMedia.Timing = .init(), onEvent: @escaping (Event) -> Void = { _ in }
    ) {
        (ownSPKIDigest, ownKey) = (identity.spkiDigest, identity.publicKey)
        (self.hub, self.devices) = (hub, devices)
        (self.mediaTiming, self.onEvent) = (mediaTiming, onEvent)
    }

    /// Serves the session until it ends, and returns why. Throws if it failed. `each` runs
    /// between the messages, for what the owner wants to do on this thread.
    func run(_ channel: MemberChannel, each: (MemberChannel) throws -> Void = { _ in }) throws -> String {
        begin(channel)
        defer { finish() }
        while try channel.work(waitingUpTo: Self.pollMilliseconds) {
            try advance()
            try each(channel)
        }
        return channel.endReason
    }

    // What `run` does, for an owner that has to look after more.

    func begin(_ channel: MemberChannel) { self.channel = channel }

    /// Ends whatever runs, and frees the devices. The channel may still be closed after it.
    func finish() {
        guard channel != nil else { return }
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
        offering.insert(to)
        channel.request(open) { [unowned self] opened in
            offering.remove(to)
            guard opened.form == .result else {
                offersAgainAt[to] = .now + Self.retryInterval
                return onEvent(.refused(.sound, code: opened.errorCode, isRetryable: opened.isRetryable))
            }
            // A new configuration may have ended it before the answer came.
            guard channel.stream(opened.streamID) != nil else { return }
            var stream = Stream(kind: .sound, isSentHere: true)
            (stream.firstMediaTimestamp, stream.speakers) = (firstMediaTimestamp, to)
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
                return onEvent(.refused(.sound, code: started.errorCode, isRetryable: started.isRetryable))
            }
            streams[id]!.isStarted = true
            media?.send(.start(streamID: id, firstMediaTimestamp: nil))
            if let media, let sound = devices.sound {
                sound.start(for: listener(id)) { [weak media] in media?.transmit($0, on: id) }
            }
            onEvent(.sending(streamID: id, .sound))
        }
    }

    private func listener(_ id: UInt32) -> String { "\(channel.sessionID.base64EncodedString()) \(id)" }

    /// Sends the sound of this computer wherever a route takes it.
    private func keepSending() {
        guard devices.keepsShared, devices.sound != nil, channel.isReady, channel.isInStep,
            let group = channel.group?.configuration, let own = group.position(ofPublicKey: ownKey),
            let peer = group.position(ofPublicKey: channel.peerKey)
        else { return }
        for route in group.routes where route.kind == .sound && route.from == own && route.to == peer {
            let to = route.toDevice
            guard !offering.contains(to), offersAgainAt[to].map({ $0 <= .now }) ?? true,
                !streams.values.contains(where: { $0.kind == .sound && $0.isSentHere && $0.speakers == to }),
                isWorking(route.fromDevice, .sound, .provides)
            else { continue }
            openSound(from: route.fromDevice, to: to, playoutTargetMilliseconds: 120, firstMediaTimestamp: 0)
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

    // MARK: The clipboard, input and the camera, which have a connection of their own

    /// Shares the clipboard, or the mouse and keyboard. Only the end that opened the session does
    /// this, and only while both ends have the same configuration. A lost connection is opened
    /// again.
    func openShared(_ kind: DeviceKind) {
        var open = MemberMessage.request(.streamOpen)
        open.streamKind = kind
        asking.insert(kind)
        channel.request(open) { [unowned self] opened in
            asking.remove(kind)
            guard opened.form == .result else {
                asksAgainAt[kind] = .now + Self.retryInterval
                return onEvent(.refused(kind, code: opened.errorCode, isRetryable: opened.isRetryable))
            }
            guard channel.stream(opened.streamID) != nil else { return }
            streams[opened.streamID] = Stream(kind: kind, isSentHere: true)
            startShared(opened.streamID)
        }
    }

    private func startShared(_ id: UInt32) {
        guard let kind = streams[id]?.kind else { return }
        var start = MemberMessage.request(.streamStart)
        start.streamID = id
        channel.request(start) { [unowned self] started in
            guard streams[id] != nil else { return }
            guard started.form == .result, let token = started.attachToken else {
                closeStream(id)
                asksAgainAt[kind] = .now + Self.retryInterval
                return onEvent(.refused(kind, code: started.errorCode, isRetryable: started.isRetryable))
            }
            try connect(id, showing: token)
            streams[id]!.isStarted = true
            onEvent(.sending(streamID: id, kind))
        }
    }

    /// Makes the device wait for a connection, and returns the token that this one has to show.
    private func prepare(_ id: UInt32) throws -> Data {
        guard let stream = streams[id] else { throw ReceiverError.removed }
        if stream.kind == .camera, let camera = devices.camera, let video = stream.video {
            return try camera.start(sessionID: channel.sessionID, streamID: id, profile: video)
        }
        if stream.kind == .clipboard, let clipboard = devices.clipboard {
            return clipboard.start(
                sessionID: channel.sessionID, streamID: id, ownKey: ownKey, peerKey: channel.peerKey)
        }
        if stream.kind == .input, let input = devices.input {
            return input.start(
                sessionID: channel.sessionID, streamID: id, isClient: channel.isOpener, routes: inputRoutes)
        }
        throw CameraCaptureError.unavailable
    }

    private var inputRoutes: LiveInput.Routes {
        guard let group = channel.group?.configuration, let own = group.position(ofPublicKey: ownKey),
            let peer = group.position(ofPublicKey: channel.peerKey)
        else { return .init(toHere: false, fromHere: false) }
        func isRouted(_ from: UInt32, _ to: UInt32) -> Bool {
            group.allows(GroupRoute(kind: .input, from: from, to: to))
        }
        return .init(toHere: isRouted(peer, own), fromHere: isRouted(own, peer))
    }

    /// Opens the connection on a thread of its own, shows the other end its token, and serves it.
    private func connect(_ id: UInt32, showing token: Data) throws {
        guard let dial = devices.dial else { throw CameraCaptureError.unavailable }
        let own = try prepare(id)
        streams[id]!.connection += 1
        let (number, sessionID, kind) = (streams[id]!.connection, channel.sessionID, streams[id]!.kind)
        let thread = Thread { [devices = Handed(devices), finished] in
            defer { finished.add(id, number) }
            guard let connection = try? dial() else { return }
            func show(_ hello: Data?) -> Bool {
                hello != nil && (try? connection.tls.sendAll(hello!)) != nil
            }
            switch kind {
            case .camera:
                guard show(try? ProtocolCore.encode(
                    VideoAttach(sessionID: sessionID, streamID: id, token: token))) else { return }
                devices.value.camera?.serve(
                    connection, as: VideoAttach(sessionID: sessionID, streamID: id, token: own))
            case .input:
                guard show(try? ProtocolCore.encode(
                    InputAttach(sessionID: sessionID, streamID: id, token: token))) else { return }
                devices.value.input?.serve(
                    connection, as: InputAttach(sessionID: sessionID, streamID: id, token: own))
            default:
                guard show(try? ProtocolCore.encode(
                    ClipboardAttach(sessionID: sessionID, streamID: id, token: token))) else { return }
                devices.value.clipboard?.serve(
                    connection, as: ClipboardAttach(sessionID: sessionID, streamID: id, token: own))
            }
        }
        thread.name = "GhostMedia \(kind)"
        thread.start()
    }

    /// The camera, the clipboard and input may be used from any thread.
    private struct Handed: @unchecked Sendable {
        let value: MemberDevices
        init(_ value: MemberDevices) { self.value = value }
    }

    private static func isShared(_ kind: DeviceKind?) -> Bool { kind == .clipboard || kind == .input }

    private static func profile(_ asked: MemberVideoProfile) -> VideoProfile? {
        [VideoProfile.hd720, .hd1080].first {
            MemberVideoProfile(
                width: UInt32($0.width), height: UInt32($0.height),
                framesPerSecond: UInt32($0.framesPerSecond)) == asked
        }
    }

    // MARK: Between the messages

    /// Call after each `work` of the channel.
    func advance() throws {
        for (id, connection) in finished.take()
        where Self.isShared(streams[id]?.kind) && streams[id]!.isStarted && streams[id]!.connection == connection {
            streams[id]!.startAgainAt = .now + Self.retryInterval
        }
        for (id, stream) in streams {
            guard let time = stream.startAgainAt, .now >= time, channel.isInStep else { continue }
            streams[id]!.startAgainAt = nil
            startShared(id)
        }
        try tellAboutDevices()
        readDevices()
        keepShared()
        keepSending()
        if let failure = media?.failureDescription { throw ReceiverError.mediaWorkerFailed(failure) }
        for event in media?.takeEvents() ?? [] {
            switch event {
            case .pathReady(let id, _): pathReady(id)
            case .pathLost(let id): try lose(id, reason: "path_lost")
            case .rekeyDue(let id): rekey(id)
            }
        }
        if let camera = devices.camera, !camera.isRunning(for: channel.sessionID) {
            for (id, stream) in streams where stream.kind == .camera && stream.isStarted {
                try lose(id, reason: camera.isPermitted ? "capture_ended" : "permission_withdrawn")
            }
        }
        if devices.clipboard?.isPermitted == false {
            for (id, stream) in streams where stream.kind == .clipboard && stream.isStarted {
                try lose(id, reason: "permission_withdrawn")
            }
        }
        // The device can end on its own, or macOS can take away the permission.
        if let microphone = devices.microphone, !microphone.isRunning(for: channel.sessionID) {
            for (id, stream) in streams where stream.kind == .microphone && stream.isStarted {
                try lose(id, reason: microphone.isPermitted ? "capture_ended" : "permission_withdrawn")
            }
        }
    }

    private func keepShared() {
        guard devices.keepsShared, channel.isOpener, channel.isReady, channel.isInStep else { return }
        for kind in [DeviceKind.clipboard, .input]
        where !asking.contains(kind) && !streams.values.contains(where: { $0.kind == kind }) {
            guard asksAgainAt[kind].map({ $0 <= .now }) ?? true, mayShare(kind) else { continue }
            openShared(kind)
        }
    }

    private func mayShare(_ kind: DeviceKind) -> Bool {
        if kind == .input { return devices.input != nil && inputRoutes != .init(toHere: false, fromHere: false) }
        guard devices.clipboard?.isPermitted == true, let group = channel.group?.configuration else { return false }
        return [ownKey, channel.peerKey].allSatisfy {
            guard let place = group.position(ofPublicKey: $0) else { return false }
            return group.allows(GroupRoute(kind: .clipboard, from: place, to: GroupRoute.nobody))
        }
    }

    /// A stop here counts before anything that macOS says.
    private var deviceList: MemberDeviceList {
        var all = devices.list()
        for index in all.indices {
            switch all[index].kind {
            case .microphone where devices.microphone?.isPermitted == false: all[index].state = .stopped
            case .camera where devices.camera?.isPermitted == false: all[index].state = .stopped
            default: break
            }
        }
        return MemberDeviceList(
            name: devices.name(), devices: all, input: devices.input?.deviceState ?? .missing,
            clipboard: devices.clipboard.map { $0.isPermitted ? .ready : .stopped } ?? .missing)
    }

    /// Reads the other end's list, now and whenever it says that something changed.
    private func readDevices() {
        guard let time = readsDevicesAt, .now >= time, !isReadingDevices, channel.isReady else { return }
        (readsDevicesAt, isReadingDevices) = (nil, true)
        readDevices(after: 0, before: [])
    }

    private func readDevices(after: UInt64, before: [MemberDevice]) {
        var ask = MemberMessage.request(.deviceList)
        ask.after = after
        channel.request(ask) { [unowned self] answer in
            guard answer.form == .result, let input = answer.inputState, let clipboard = answer.clipboardState else {
                (isReadingDevices, readsDevicesAt) = (false, .now + Self.retryInterval)
                return
            }
            let all = before + answer.devices
            // The list may have changed between two parts. Then it is read again from the start.
            if answer.hasMoreDevices, readsDevicesAt == nil, let last = all.last {
                return readDevices(after: last.id, before: all)
            }
            isReadingDevices = false
            guard readsDevicesAt == nil else { return }
            onEvent(.devices(MemberDeviceList(
                name: answer.computerName, devices: all, input: input, clipboard: clipboard)))
        }
    }

    private func tellAboutDevices() throws {
        guard let known = listed, .now >= nextLook else { return }
        nextLook = .now + Self.lookInterval
        let now = deviceList
        guard now != known else { return }
        listed = now
        try channel.tell(.event(.deviceChanged))
    }

    /// Something that this end sends has stopped, and the other end has to know.
    private func lose(_ id: UInt32, reason: String) throws {
        guard let stream = streams[id] else { return }
        if stream.kind == .sound || Self.isShared(stream.kind) && channel.isOpener { return closeStream(id) }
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
        switch stream.kind {
        case .microphone: devices.microphone?.stop(for: channel.sessionID)
        case .camera: devices.camera?.stop(for: channel.sessionID)
        case .clipboard: devices.clipboard?.stop(for: channel.sessionID)
        case .input: devices.input?.stop(for: channel.sessionID)
        case .sound where stream.isSentHere:
            devices.sound?.stop(for: listener(id))
            offersAgainAt[stream.speakers] = .now + Self.retryInterval
        default: break
        }
        streams[id]!.startAgainAt = nil
        media?.send(closes ? .close(streamID: id) : .stop(streamID: id))
        streams[id]!.isStarted = false
        guard stream.isStarted else { return }
        onEvent(stream.isSentHere ? .stoppedSending(streamID: id) : .silent(streamID: id))
    }

    // MARK: MemberHandler

    func isReady() {
        let media = MemberMedia(
            socket: hub.socket, mixer: hub.mixer, peerHost: channel.connection.host, peerPort: channel.peerUDPPort,
            sessionID: channel.sessionID, isOpener: channel.isOpener, timing: mediaTiming)
        self.media = media
        hub.add(media)
        readsDevicesAt = .now
        onEvent(.ready)
    }

    func groupChanged() {
        devices.input?.setRoutes(inputRoutes, for: channel.sessionID)
        onEvent(.groupChanged)
    }

    func ended(_ lost: [MemberSession.Stream]) {
        for stream in lost {
            end(stream.id, closes: true)
            streams[stream.id] = nil
        }
    }

    func received(event: MemberMessage) {
        switch event.kind {
        case .deviceChanged: readsDevicesAt = .now
        case .streamStopped:
            // The end that opened a shared stream asks for a new one after a while.
            if let kind = streams[event.streamID]?.kind, Self.isShared(kind), channel.isOpener {
                asksAgainAt[kind] = .now + Self.retryInterval
                closeStream(event.streamID)
            } else {
                end(event.streamID)
            }
        default: break
        }
    }

    func received(request: MemberMessage) throws {
        let id = request.streamID
        switch request.kind {
        case .deviceList:
            var answer = MemberMessage.result(.deviceList)
            let list = deviceList
            // What the first part of a list began with is what the other end knows.
            if request.after == 0 { (listed, nextLook) = (list, .now + Self.lookInterval) }
            try answer.setDevices(from: list, after: request.after)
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
        case .cameraKeyframe:
            devices.camera?.requestKeyframe(for: channel.sessionID)
            try channel.answer(.result(.cameraKeyframe))
        default: try channel.refuse("DEVICE_UNAVAILABLE", isRetryable: true)
        }
    }

    private func isWorking(_ id: UInt64, _ kind: DeviceKind, _ part: MemberDevice.Part) -> Bool {
        deviceList.devices.contains { $0.id == id && $0.kind == kind && $0.part == part && $0.state == .ready }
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
        case .camera where devices.camera != nil && isWorking(request.fromDevice, .camera, .provides):
            guard let video = Self.profile(request.videoProfile) else {
                return try channel.refuse("UNSUPPORTED_PROFILE")
            }
            // One picture size and connection for each session.
            guard !streams.values.contains(where: { $0.kind == .camera }) else {
                return try channel.refuse("RESOURCE_BUSY", isRetryable: true)
            }
            try channel.answer(.result(.streamOpen)) { [unowned self] id in
                streams[id] = Stream(kind: .camera, isSentHere: true)
                streams[id]!.video = video
            }
        case .clipboard where devices.clipboard?.isPermitted == true:
            try channel.answer(.result(.streamOpen)) { [unowned self] id in
                streams[id] = Stream(kind: .clipboard, isSentHere: true)
            }
        case .input where devices.input != nil:
            try channel.answer(.result(.streamOpen)) { [unowned self] id in
                streams[id] = Stream(kind: .input, isSentHere: true)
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
        if stream.kind == .camera || Self.isShared(stream.kind) {
            do {
                // The other end's token means that this end opens the connection.
                if let token = request.attachToken { try connect(id, showing: token) }
                else { try answer.setAttachToken(prepare(id)) }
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
