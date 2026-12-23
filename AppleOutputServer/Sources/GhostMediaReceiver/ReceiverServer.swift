import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge
import GhostMediaVideo

public struct ReceiverConfiguration: Sendable {
    public var identity: AppleOutputIdentity
    /// The one Windows client allowed to connect.
    public var clientSPKIDigest: Data
    /// The user's name for that client. Nil shows the name it gives itself.
    public var clientLabel: String?
    /// Zero picks a free port.
    public var tcpPort: UInt16
    public var udpPort: UInt16

    public init(
        identity: AppleOutputIdentity, clientSPKIDigest: Data, clientLabel: String? = nil,
        tcpPort: UInt16, udpPort: UInt16
    ) {
        self.identity = identity
        self.clientSPKIDigest = clientSPKIDigest
        self.clientLabel = clientLabel
        self.tcpPort = tcpPort
        self.udpPort = udpPort
    }
}

public enum ReceiverEvent: Equatable, Sendable {
    case connected(host: String)
    /// The name the client gave itself; a label, not an identity.
    case identified(clientName: String)
    case pathReady
    case started(firstMediaTimestamp: UInt64)
    case stopped
    case closed
}

/// Accepts one pinned Windows client at a time and plays its stream through a sink.
///
/// It listens on every IPv4 interface and does not yet react to interface loss or enforce
/// the 12-hour session limit.
public final class ReceiverServer: @unchecked Sendable {
    /// A connection with no control message for this long is dropped (docs/03 section 6).
    private static let controlTimeoutMilliseconds: UInt32 = 6_000

    private let configuration: ReceiverConfiguration
    private let sink: any PlayoutSink
    private let microphone: (any MicrophoneSource)?
    private let camera: LiveCamera?
    private let input: LiveInput?
    private let clipboard: LiveClipboard?
    private let onEvent: @Sendable (ReceiverEvent) -> Void
    private let listener: TCPSocket
    private let acceptor: ConnectionAcceptor
    private let udp: UDPSocket
    private let bootID = UUID().uuidString.lowercased()
    private let lock = NSLock()
    private var worker: MediaWorker?  // Guarded by lock.
    private var lastMetrics = ReceiverMetrics()  // Guarded by lock.
    private var cancelled = false  // Guarded by lock.

    /// Binds both sockets. A nil `microphone`, `camera`, `input` or `clipboard` means
    /// that this host does not support one.
    /// `onEvent` runs on the thread that calls `serveOne`.
    public convenience init(
        configuration: ReceiverConfiguration,
        sink: any PlayoutSink,
        microphone: (any MicrophoneSource)? = nil,
        camera: LiveCamera? = nil,
        input: LiveInput? = nil,
        clipboard: LiveClipboard? = nil,
        onEvent: @escaping @Sendable (ReceiverEvent) -> Void = { _ in }
    ) throws {
        try self.init(
            configuration: configuration, sink: sink, microphone: microphone, camera: camera,
            input: input, clipboard: clipboard, onEvent: onEvent, onVideo: { [weak camera] in camera?.attach($0) }
        )
    }

    init(
        configuration: ReceiverConfiguration,
        sink: any PlayoutSink,
        microphone: (any MicrophoneSource)?,
        camera: LiveCamera?,
        input: LiveInput? = nil,
        clipboard: LiveClipboard? = nil,
        onEvent: @escaping @Sendable (ReceiverEvent) -> Void,
        onVideo: @escaping @Sendable (SecureConnection) -> Void
    ) throws {
        self.configuration = configuration
        self.sink = sink
        self.microphone = microphone
        self.camera = camera
        self.input = input
        self.clipboard = clipboard
        self.onEvent = onEvent
        _ = try ProtocolCore.version()
        listener = try TCPSocket.listen(
            port: configuration.tcpPort, timeoutMilliseconds: Self.controlTimeoutMilliseconds
        )
        udp = try UDPSocket(
            port: configuration.udpPort, timeoutMilliseconds: MediaWorker.pollMilliseconds
        )
        acceptor = ConnectionAcceptor(
            listener: listener, identity: configuration.identity,
            clientSPKIDigest: configuration.clientSPKIDigest,
            timeoutMilliseconds: Self.controlTimeoutMilliseconds, onVideo: onVideo,
            onInput: { [weak input] in input?.attach($0) },
            onClipboard: { [weak clipboard] in clipboard?.attach($0) }
        )
    }

    deinit { acceptor.cancel() }

    public func tcpPort() throws -> UInt16 { try listener.localPort() }

    /// Safe to call from any thread.
    public var metrics: ReceiverMetrics {
        lock.withLock { worker?.latestMetrics ?? lastMetrics }
    }

    public var isCancelled: Bool { lock.withLock { cancelled } }

    /// Stops media at once, and makes `serveOne` throw `ReceiverError.cancelled` within
    /// the control timeout.
    public func cancel() {
        lock.withLock {
            cancelled = true
            worker?.requestExit()
        }
        acceptor.cancel()
        microphone?.stop()
        camera?.stop()
        input?.stop()
        clipboard?.stop()
    }

    /// Waits for one connection and blocks until it closes. Returns normally only if
    /// the client closed the session properly.
    public func serveOne(waitingUpTo wait: Duration) throws {
        guard let connection = acceptor.nextSession(waitingUpTo: wait) else {
            throw isCancelled ? ReceiverError.cancelled : ReceiverError.noConnection
        }
        onEvent(.connected(host: connection.host))
        try withExtendedLifetime(connection) { try serve(connection) }
    }

    private func serve(_ connection: SecureConnection) throws {
        let tls = connection.tls
        let host = connection.host
        let sessionID = (0..<16).map { _ in UInt8.random(in: .min ... .max) }
        let sessionText = sessionID.map { String(format: "%02x", $0) }.joined()
        let udpPort = try udp.localPort()
        let serverID = configuration.identity.serverID.uuidString.lowercased()
        var control = try ControlSession(configuration: ControlSessionConfiguration(
            serverID: serverID, bootID: bootID, sessionID: sessionText,
            appleUDPPort: UInt32(udpPort), microphoneSupported: microphone != nil,
            cameraSupported: camera != nil, inputSupported: input != nil,
            clipboardSupported: clipboard != nil
        ))
        var decoder = ControlFrameDecoder()
        decoder.append(connection.received)
        var pathEpoch: UInt32?
        var rekeyedEpoch: UInt32?
        var streamID: UInt32 = 0  // Zero while no stream is open.
        var microphoneID: UInt32 = 0  // Likewise.
        var microphonePathEpoch: UInt32?
        var microphoneRekeyedEpoch: UInt32?
        var isMicrophoneStarted = false
        var microphoneNotices: MicrophoneNotices?  // Nil until the client negotiates it.
        var cameraID: UInt32 = 0  // Zero while no stream is open.
        var isCameraStarted = false
        var inputID: UInt32 = 0  // Zero while no stream is open.
        var clipboardID: UInt32 = 0  // Likewise.
        var cameraNotices: MicrophoneNotices?  // The same rules apply.

        defer {
            microphone?.stop()
            camera?.stop()
            input?.stop()
            clipboard?.stop()
            let ending = lock.withLock { worker }
            ending?.shutDown()
            lock.withLock {
                if let ending { lastMetrics = ending.latestMetrics }
                worker = nil
            }
        }

        while true {
            let payload = try receive(tls, decoder: &decoder)
            guard !isCancelled else { throw ReceiverError.cancelled }
            let message = try ProtocolCore.parseControlMessage(payload)
            guard let id = message.id else {
                throw ReceiverError.unexpectedRequest(message.type)
            }
            if let failure = worker?.failureDescription {
                throw ReceiverError.mediaWorkerFailed(failure)
            }
            if let epoch = worker?.answeredPathEpoch, epoch != pathEpoch,
               (try? control.markPathValidated(streamID: streamID, keyEpoch: epoch)) != nil {
                pathEpoch = epoch
                onEvent(.pathReady)
            }
            if microphoneID != 0, let epoch = worker?.answeredMicrophonePathEpoch,
               epoch != microphonePathEpoch,
               (try? control.markPathValidated(streamID: microphoneID, keyEpoch: epoch)) != nil {
                microphonePathEpoch = epoch
            }
            // The client pings every two seconds, so it hears of a change here soon. No audio
            // is sent after capture ends.
            if let microphone, let notices = microphoneNotices?.next(
                isStarted: isMicrophoneStarted, isRunning: microphone.isRunning,
                isPermitted: microphone.isPermitted, grantCount: microphone.grantCount
            ) {
                for notice in notices {
                    switch notice {
                    case .stopped(let reason):
                        isMicrophoneStarted = false
                        worker?.send(.stopMicrophone)
                        try send(tls, [
                            "v": 1, "type": "event.stream.stopped",
                            "stream_id": Int(microphoneID), "reason": reason,
                        ])
                    case .permitted:
                        try send(tls, ["v": 1, "type": "event.microphone.permitted"])
                    }
                }
            }
            if let camera, let notices = cameraNotices?.next(
                isStarted: isCameraStarted, isRunning: camera.isRunning,
                isPermitted: camera.isPermitted, grantCount: camera.grantCount
            ) {
                for notice in notices {
                    switch notice {
                    case .stopped(let reason):
                        isCameraStarted = false
                        try send(tls, [
                            "v": 1, "type": "event.stream.stopped",
                            "stream_id": Int(cameraID), "reason": reason,
                        ])
                    case .permitted:
                        try send(tls, ["v": 1, "type": "event.camera.permitted"])
                    }
                }
            }
            // Read for every request, so a change applies to the next open or start.
            try control.setCameraPermitted(camera?.isPermitted ?? false)
            try control.setMicrophonePermitted(microphone?.isPermitted ?? false)

            let now = DispatchTime.now().uptimeNanoseconds
            let action: ControlSessionAction
            do {
                action = try control.ingest(payload, nowNanoseconds: now)
            } catch ProtocolCoreError.callFailed(_, status: "GM_STATE_CONFLICT") {
                try sendError(tls, id: id, code: "STATE_CONFLICT")
                continue
            } catch ProtocolCoreError.callFailed(_, status: "GM_UNAUTHORIZED") {
                try sendError(tls, id: id, code: "FORBIDDEN")
                continue
            }

            if action.isInput, let input {
                let stream = Int(action.streamID)
                switch action.kind {
                case .streamOpenResult:
                    inputID = action.streamID
                    try sendResult(tls, id: id, ["stream_id": stream, "state": "open"])
                case .streamStartResult:
                    // Needs no permission: the client asks for that each time it takes control.
                    let token = input.start(
                        sessionID: Data(sessionID), streamID: action.streamID
                    )
                    try sendResult(tls, id: id, [
                        "state": "started",
                        "attach_token": token.map { String(format: "%02x", $0) }.joined(),
                    ])
                case .streamStopResult, .streamCloseResult:
                    let isClose = action.kind == .streamCloseResult
                    // A repeated close can arrive after a new stream has opened.
                    if action.streamID == inputID {
                        input.stop()
                        if isClose { inputID = 0 }
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": stream, "state": isClose ? "closed" : "stopped",
                    ])
                default:
                    throw ReceiverError.unexpectedRequest(message.type)
                }
                continue
            }

            if action.isClipboard, let clipboard {
                let stream = Int(action.streamID)
                switch action.kind {
                case .streamOpenResult:
                    clipboardID = action.streamID
                    try sendResult(tls, id: id, ["stream_id": stream, "state": "open"])
                case .streamStartResult:
                    // Needs no permission: each computer checks its own for every message.
                    let token = clipboard.start(
                        sessionID: Data(sessionID), streamID: action.streamID
                    )
                    try sendResult(tls, id: id, [
                        "state": "started",
                        "attach_token": token.map { String(format: "%02x", $0) }.joined(),
                    ])
                case .streamStopResult, .streamCloseResult:
                    let isClose = action.kind == .streamCloseResult
                    // A repeated close can arrive after a new stream has opened.
                    if action.streamID == clipboardID {
                        clipboard.stop()
                        if isClose { clipboardID = 0 }
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": stream, "state": isClose ? "closed" : "stopped",
                    ])
                default:
                    throw ReceiverError.unexpectedRequest(message.type)
                }
                continue
            }

            if let size = action.cameraSize, let camera {
                let stream = Int(action.streamID)
                switch action.kind {
                case .streamOpenResult:
                    cameraID = action.streamID
                    try sendResult(tls, id: id, [
                        "stream_id": stream,
                        "profile": [
                            "codec": "h264", "width": size.width, "height": size.height,
                            "frames_per_second": size.framesPerSecond,
                        ],
                    ])
                case .streamStartResult:
                    let token: Data
                    do {
                        token = try camera.start(
                            sessionID: Data(sessionID), streamID: action.streamID,
                            profile: size.height > 720 ? .hd1080 : .hd720
                        )
                    } catch {
                        isCameraStarted = false
                        camera.stop()
                        try sendError(tls, id: id, code: "DEVICE_UNAVAILABLE")
                        continue
                    }
                    isCameraStarted = true
                    try sendResult(tls, id: id, [
                        "state": "started",
                        "attach_token": token.map { String(format: "%02x", $0) }.joined(),
                    ])
                case .cameraKeyframeResult:
                    camera.requestKeyframe()
                    try sendResult(tls, id: id, ["stream_id": stream, "state": "requested"])
                case .streamStopResult, .streamCloseResult:
                    let isClose = action.kind == .streamCloseResult
                    // A repeated close can arrive after a new stream has opened.
                    if action.streamID == cameraID {
                        camera.stop()
                        isCameraStarted = false
                        if isClose { cameraID = 0 }
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": stream, "state": isClose ? "closed" : "stopped",
                    ])
                default:
                    throw ReceiverError.unexpectedRequest(message.type)
                }
                continue
            }

            if action.isMicrophone {
                switch action.kind {
                case .streamOpenResult:
                    if action.streamID != microphoneID {
                        microphoneID = action.streamID
                        microphonePathEpoch = nil
                        microphoneRekeyedEpoch = nil
                        worker?.send(.openMicrophone(streamID: microphoneID, epoch: try deriveEpoch(
                            tls, sessionID: sessionID, streamID: microphoneID, epoch: action.keyEpoch
                        )))
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": Int(action.streamID), "key_epoch": Int(action.keyEpoch),
                        "profile": Self.microphoneProfile, "packet_interval_us": 5_000,
                        "path_state": "probing",
                    ])
                case .streamStartResult:
                    guard let microphone, let current = lock.withLock({ worker }) else {
                        throw ReceiverError.unexpectedRequest(message.type)
                    }
                    let first: UInt64
                    do {
                        first = try microphone.start { [weak current] in current?.sendMicrophone($0) }
                    } catch {
                        try sendError(tls, id: id, code: "DEVICE_UNAVAILABLE")
                        continue
                    }
                    current.send(.startMicrophone)
                    isMicrophoneStarted = true
                    try sendResult(tls, id: id, [
                        "state": "started", "first_media_timestamp": String(first),
                    ])
                case .streamStopResult:
                    microphone?.stop()
                    worker?.send(.stopMicrophone)
                    isMicrophoneStarted = false
                    try sendResult(tls, id: id, [
                        "stream_id": Int(action.streamID), "state": "stopped",
                    ])
                case .streamCloseResult:
                    // A repeated close can arrive after a new stream has opened.
                    if action.streamID == microphoneID {
                        microphone?.stop()
                        worker?.send(.closeMicrophone)
                        isMicrophoneStarted = false
                        microphoneID = 0
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": Int(action.streamID), "state": "closed",
                    ])
                case .streamRekeyResult:
                    if microphoneRekeyedEpoch != action.keyEpoch {
                        microphoneRekeyedEpoch = action.keyEpoch
                        worker?.send(.rekeyMicrophone(try deriveEpoch(
                            tls, sessionID: sessionID, streamID: microphoneID, epoch: action.keyEpoch
                        )))
                    }
                    try sendResult(tls, id: id, [
                        "stream_id": Int(action.streamID), "key_epoch": Int(action.keyEpoch),
                        "state": "rekeying",
                    ])
                default:
                    throw ReceiverError.unexpectedRequest(message.type)
                }
                continue
            }

            switch action.kind {
            case .sessionHelloResult:
                guard message.role == "win-client", let port = message.udpPort.flatMap(UInt16.init(exactly:))
                else { throw ReceiverError.unexpectedRequest(message.type) }
                let created = MediaWorker(
                    socket: udp, sink: sink, peerHost: host, peerPort: port, sessionID: sessionID,
                    onMicrophoneExpired: { [microphone] in microphone?.stop() }
                )
                lock.withLock {
                    worker = created
                    if cancelled { created.requestExit() }
                }
                created.start()
                if action.microphoneCapability, let microphone {
                    microphoneNotices = MicrophoneNotices(grantCount: microphone.grantCount)
                }
                if action.cameraCapability, let camera {
                    cameraNotices = MicrophoneNotices(grantCount: camera.grantCount)
                }
                onEvent(.identified(
                    clientName: configuration.clientLabel ?? message.clientName ?? ""
                ))
                var capabilities: [String: Any] = [
                    "audio_send": false, "audio_receive": true,
                    "microphone": action.microphoneCapability,
                    "camera": action.cameraCapability,
                    "audio_profiles": [Self.pcmProfile],
                ]
                if let isSupported = action.inputCapability { capabilities["input"] = isSupported }
                if let isSupported = action.clipboardCapability {
                    capabilities["clipboard"] = isSupported
                }
                try sendResult(tls, id: id, [
                    "version": 1, "role": "apple-output-server", "server_id": serverID,
                    "session_id": sessionText, "boot_id": bootID, "udp_port": Int(udpPort),
                    "capabilities": capabilities,
                    "limits": [
                        "max_audio_subscribers": 1,
                        "playout_target_ms_min": 15, "playout_target_ms_max": 120,
                    ],
                ])
            case .transportBindResult:
                try sendResult(tls, id: id, ["udp_port": Int(udpPort), "path_state": "bound"])
            case .streamOpenResult:
                guard message.profile?.codec == .pcmS16LE,
                      let target = message.playoutTargetMilliseconds else {
                    try sendError(tls, id: id, code: "UNSUPPORTED_PROFILE")
                    throw ReceiverError.unexpectedRequest("stream.open profile")
                }
                if action.streamID != streamID {
                    streamID = action.streamID
                    pathEpoch = nil
                    rekeyedEpoch = nil
                    worker?.send(.open(
                        streamID: streamID,
                        epoch: try deriveEpoch(
                            tls, sessionID: sessionID, streamID: streamID, epoch: action.keyEpoch
                        ),
                        playoutTargetMilliseconds: target
                    ))
                }
                try sendResult(tls, id: id, [
                    "stream_id": Int(action.streamID), "key_epoch": Int(action.keyEpoch),
                    "profile": Self.pcmProfile, "packet_interval_us": 5_000,
                    "path_state": "probing",
                ])
            case .streamStartResult:
                guard let first = message.firstMediaTimestamp.flatMap({ UInt64($0) }) else {
                    throw ReceiverError.unexpectedRequest(message.type)
                }
                worker?.send(.start(firstMediaTimestamp: first))
                try sendResult(tls, id: id, ["state": "started"])
                onEvent(.started(firstMediaTimestamp: first))
            case .streamStopResult:
                worker?.send(.stop)
                try sendResult(tls, id: id, ["stream_id": Int(action.streamID), "state": "stopped"])
                onEvent(.stopped)
            case .streamCloseResult:
                worker?.send(.close)
                streamID = 0
                try sendResult(tls, id: id, ["stream_id": Int(action.streamID), "state": "closed"])
            case .streamRekeyResult:
                if rekeyedEpoch != action.keyEpoch {
                    rekeyedEpoch = action.keyEpoch
                    worker?.send(.rekey(try deriveEpoch(
                        tls, sessionID: sessionID, streamID: streamID, epoch: action.keyEpoch
                    )))
                }
                try sendResult(tls, id: id, [
                    "stream_id": Int(action.streamID), "key_epoch": Int(action.keyEpoch),
                    "state": "rekeying",
                ])
            case .pingResult:
                try sendResult(tls, id: id, [
                    "token": message.token ?? "", "monotonic_ns": String(now),
                ])
            case .statusResult:
                // Needs the view_status permission, which no client can be granted yet.
                try sendError(tls, id: id, code: "FORBIDDEN")
            case .sessionCloseResult:
                worker?.send(.close)
                // The client may already have gone; it accepts either outcome.
                try? sendResult(tls, id: id, ["state": "closed"])
                onEvent(.closed)
                return
            case .cameraKeyframeResult, .pathValidated, .errorResult, .errorClose, .unknown:
                throw ReceiverError.unexpectedRequest(message.type)
            }
        }
    }

    private static var pcmProfile: [String: Any] {
        [
            "codec": "pcm_s16le", "sample_rate_hz": 48_000, "channels": 2,
            "channel_layout": "stereo", "frames_per_packet": 240,
        ]
    }

    private static var microphoneProfile: [String: Any] {
        [
            "codec": "pcm_s16le", "sample_rate_hz": 48_000, "channels": 1,
            "channel_layout": "mono", "frames_per_packet": 240,
        ]
    }

    private func deriveEpoch(
        _ tls: AppleRuntimeTLSSession, sessionID: [UInt8], streamID: UInt32, epoch: UInt32
    ) throws -> MediaEpoch {
        let server = configuration.identity.spkiDigest
        let client = configuration.clientSPKIDigest
        func keys(_ direction: MediaDirection, from: Data, to: Data) throws -> DirectionalKeys {
            try ProtocolCore.splitExporterOutput(tls.exporter(context: ProtocolCore.exporterContext(
                ExporterContextInput(
                    sessionID: Data(sessionID), streamID: streamID, direction: direction,
                    keyEpoch: epoch, senderSPKIDigest: from, receiverSPKIDigest: to
                )
            )))
        }
        return try MediaEpoch(
            epoch: epoch,
            forward: keys(.windowsToApple, from: client, to: server),
            reverse: keys(.appleToWindows, from: server, to: client)
        )
    }

    private func receive(
        _ tls: AppleRuntimeTLSSession, decoder: inout ControlFrameDecoder
    ) throws -> Data {
        var bytes = [UInt8](repeating: 0, count: 4_096)
        while true {
            if let payload = try decoder.nextPayload() { return payload }
            let count = try tls.receive(into: &bytes)
            decoder.append(Data(bytes.prefix(count)))
        }
    }

    private func sendResult(_ tls: AppleRuntimeTLSSession, id: UInt32, _ result: [String: Any]) throws {
        try send(tls, ["v": 1, "id": Int(id), "type": "result", "result": result])
    }

    private func sendError(_ tls: AppleRuntimeTLSSession, id: UInt32, code: String) throws {
        try send(tls, [
            "v": 1, "id": Int(id), "type": "error",
            "error": ["code": code, "message": "request refused", "retryable": false],
        ])
    }

    private func send(_ tls: AppleRuntimeTLSSession, _ object: [String: Any]) throws {
        let data = try JSONSerialization.data(
            withJSONObject: object, options: [.sortedKeys, .withoutEscapingSlashes]
        )
        let json = String(decoding: data, as: UTF8.self)
        _ = try ProtocolCore.parseControlMessage(json)  // Never emit an invalid message.
        try tls.sendAll(ProtocolCore.encodeControlFrame(json))
    }
}
