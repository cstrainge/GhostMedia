import Foundation
import GhostMediaCore

public enum MemberMessageKind: UInt32, Sendable {
    case sessionHello = 1, transportBind, groupRead, deviceList, streamOpen, streamStart, streamStop
    case streamClose, streamRekey, cameraKeyframe, ping, sessionClose
    case groupChanged = 20, deviceChanged, streamStopped
}

/// A device as `device.list` describes it.
public struct MemberDevice: Equatable, Sendable {
    public enum Part: UInt32, Sendable { case provides = 1, uses }
    public enum State: UInt32, Sendable {
        case ready = 1, missing
        /// By the operating system there.
        case notPermitted
        /// By the user of that computer, who alone can undo it.
        case stopped
    }

    public var id: UInt64
    public var kind: DeviceKind
    public var part: Part
    public var state: State
    public var label: String

    public init(id: UInt64, kind: DeviceKind, part: Part, state: State, label: String) {
        (self.id, self.kind, self.part, self.state, self.label) = (id, kind, part, state, label)
    }
}

/// Everything that `device.list` tells about a computer.
public struct MemberDeviceList: Equatable, Sendable {
    /// What the computer calls itself.
    public var name: String
    public var devices: [MemberDevice]
    /// Whether the computer can be controlled, and whether its clipboard can take part.
    public var input: MemberDevice.State
    public var clipboard: MemberDevice.State

    public init(name: String, devices: [MemberDevice], input: MemberDevice.State, clipboard: MemberDevice.State) {
        (self.name, self.devices, self.input, self.clipboard) = (name, devices, input, clipboard)
    }
}

/// The camera format that a stream asks for.
public struct MemberVideoProfile: Equatable, Sendable {
    public var width: UInt32
    public var height: UInt32
    public var framesPerSecond: UInt32

    public init(width: UInt32, height: UInt32, framesPerSecond: UInt32) {
        (self.width, self.height, self.framesPerSecond) = (width, height, framesPerSecond)
    }
}

/// One control message between two members, docs/14. Which properties count depends on the
/// form and the kind. The shared code checks both when it encodes and decodes.
public struct MemberMessage: Sendable {
    public enum Form: UInt32, Sendable { case request = 1, result, error, event }

    public static let blockBytes = Int(GM_MEMBER_BLOCK_BYTES)
    public static let maximumDevices = Int(GM_MEMBER_MAX_DEVICES)

    var raw = gm_member_message()

    init() {
        raw.struct_size = MemoryLayout<gm_member_message>.size
        raw.abi_version = UInt32(GM_ABI_VERSION)
    }

    private init(_ form: Form, _ kind: MemberMessageKind?) {
        self.init()
        raw.form = form.rawValue
        raw.kind = kind?.rawValue ?? 0
    }

    public static func request(_ kind: MemberMessageKind) -> MemberMessage { MemberMessage(.request, kind) }
    /// The answer to the oldest request of the other end, which has to be of this kind.
    public static func result(_ kind: MemberMessageKind) -> MemberMessage { MemberMessage(.result, kind) }
    public static func event(_ kind: MemberMessageKind) -> MemberMessage { MemberMessage(.event, kind) }
    public static func error(_ code: String, isRetryable: Bool = false, text: String = "") throws -> MemberMessage {
        var message = MemberMessage(.error, nil)
        try setFixedText(&message.raw.error_code, to: code)
        try setFixedText(&message.raw.error_text, to: text)
        message.raw.retryable = isRetryable ? 1 : 0
        return message
    }

    // MARK: Reading and writing

    /// `answered` tells which kind of request the result with this number answers.
    public init(decoding json: Data, answered: (UInt32) -> MemberMessageKind?) throws {
        self.init()
        var form: UInt32 = 0, id: UInt32 = 0
        let peeked = json.withUnsafeBytes { gm_member_peek($0.gmBytes, &form, &id) }
        try ProtocolCore.requireOK(peeked, operation: "gm_member_peek")
        let kind = form == Form.result.rawValue ? answered(id)?.rawValue ?? 0 : 0
        let status = json.withUnsafeBytes { gm_member_decode($0.gmBytes, kind, &raw) }
        try ProtocolCore.requireOK(status, operation: "gm_member_decode")
    }

    /// The JSON without a frame around it.
    public func encoded() throws -> Data {
        var copy = raw
        var output = Data(count: Int(GM_MEMBER_MESSAGE_MAX_BYTES))
        var written = 0
        let status = output.withUnsafeMutableBytes { gm_member_encode(&copy, $0.gmMutableBytes, &written) }
        try ProtocolCore.requireOK(status, operation: "gm_member_encode")
        return Data(output.prefix(written))
    }

    // MARK: Fields

    public var form: Form? { Form(rawValue: raw.form) }
    /// Of a result, the request that it answers. An error has none.
    public var kind: MemberMessageKind? { MemberMessageKind(rawValue: raw.kind) }
    public var id: UInt32 { raw.id }

    public var udpPort: UInt32 {
        get { raw.udp_port }
        set { raw.udp_port = newValue }
    }
    public var streamID: UInt32 {
        get { raw.stream_id }
        set { raw.stream_id = newValue }
    }
    public var streamKind: DeviceKind? {
        get { DeviceKind(rawValue: raw.stream_kind) }
        set { raw.stream_kind = newValue?.rawValue ?? 0 }
    }
    public var keyEpoch: UInt32 {
        get { raw.key_epoch }
        set { raw.key_epoch = newValue }
    }
    public var playoutTargetMilliseconds: UInt32 {
        get { raw.playout_target_ms }
        set { raw.playout_target_ms = newValue }
    }
    public var fromDevice: UInt64 {
        get { raw.from_device }
        set { raw.from_device = newValue }
    }
    public var toDevice: UInt64 {
        get { raw.to_device }
        set { raw.to_device = newValue }
    }
    public var firstMediaTimestamp: UInt64? {
        get { raw.has_timestamp != 0 ? raw.first_media_timestamp : nil }
        set { (raw.has_timestamp, raw.first_media_timestamp) = (newValue == nil ? 0 : 1, newValue ?? 0) }
    }
    public var monotonicNanoseconds: UInt64 {
        get { raw.monotonic_ns }
        set { raw.monotonic_ns = newValue }
    }
    /// Only the greeting of a computer that joins has none.
    public var group: GroupVersion? {
        let isOptional = form == .request && kind == .sessionHello
        return isOptional && raw.has_group == 0 ? nil : GroupVersion(raw: raw.group)
    }
    public mutating func setGroup(_ version: GroupVersion?) throws {
        raw.group = try version?.raw() ?? gm_member_group()
        raw.has_group = version == nil ? 0 : 1
    }
    public var bootID: UUID {
        get { UUID(uuid: raw.boot_id) }
        set { raw.boot_id = newValue.uuid }
    }
    public var sessionID: Data { fixedBytes(raw.session_id) }
    public mutating func setSessionID(_ id: Data) throws { try setFixedBytes(&raw.session_id, to: id) }
    /// A secret. Never log it.
    public var attachToken: Data? { raw.has_token != 0 ? fixedBytes(raw.attach_token) : nil }
    public mutating func setAttachToken(_ token: Data) throws {
        try setFixedBytes(&raw.attach_token, to: token)
        raw.has_token = 1
    }
    public var audioProfile: AudioProfile { ProtocolCore.audioProfile(from: raw.audio) }
    public mutating func setAudioProfile(_ profile: AudioProfile) { raw.audio = ProtocolCore.rawAudioProfile(from: profile) }
    public var videoProfile: MemberVideoProfile {
        get {
            MemberVideoProfile(
                width: raw.video.width, height: raw.video.height, framesPerSecond: raw.video.frames_per_second)
        }
        set {
            raw.video = gm_video_profile(
                codec: UInt32(GM_VIDEO_CODEC_H264.rawValue), width: newValue.width, height: newValue.height,
                frames_per_second: newValue.framesPerSecond)
        }
    }
    public var pingToken: String { fixedText(raw.token) }
    public mutating func setPingToken(_ token: String) throws { try setFixedText(&raw.token, to: token) }
    public var reason: String { fixedText(raw.reason) }
    public mutating func setReason(_ reason: String) throws { try setFixedText(&raw.reason, to: reason) }
    public var errorCode: String { fixedText(raw.error_code) }
    public var errorText: String { fixedText(raw.error_text) }
    public var isRetryable: Bool { raw.retryable != 0 }

    // MARK: Devices

    /// Of a request, the last device already read.
    public var after: UInt64 {
        get { raw.after }
        set { raw.after = newValue }
    }
    public var hasMoreDevices: Bool { raw.more != 0 }
    public var devices: [MemberDevice] {
        withUnsafeBytes(of: raw.devices) {
            $0.bindMemory(to: gm_member_device.self).prefix(Int(raw.device_count)).compactMap {
                guard let kind = DeviceKind(rawValue: $0.kind), let part = MemberDevice.Part(rawValue: $0.part),
                    let state = MemberDevice.State(rawValue: $0.state)
                else { return nil }
                return MemberDevice(id: $0.id, kind: kind, part: part, state: state, label: fixedText($0.label))
            }
        }
    }
    /// Empty in a message that holds no list.
    public var computerName: String { fixedText(raw.name) }
    /// Nil in a message that holds no list.
    public var inputState: MemberDevice.State? { MemberDevice.State(rawValue: raw.input_state) }
    public var clipboardState: MemberDevice.State? { MemberDevice.State(rawValue: raw.clipboard_state) }

    /// Fills in the answer to a `device.list` that asked for what comes after an ID.
    public mutating func setDevices(from all: MemberDeviceList, after: UInt64) throws {
        (raw.input_state, raw.clipboard_state) = (all.input.rawValue, all.clipboard.rawValue)
        try setFixedText(&raw.name, to: all.name)
        let rest = all.devices.filter { $0.id > after }.sorted { $0.id < $1.id }
        let listed = try rest.prefix(Self.maximumDevices).map { device in
            var entry = gm_member_device()
            (entry.id, entry.kind, entry.part) = (device.id, device.kind.rawValue, device.part.rawValue)
            entry.state = device.state.rawValue
            try setFixedText(&entry.label, to: device.label)
            return entry
        }
        withUnsafeMutableBytes(of: &raw.devices) {
            let places = $0.bindMemory(to: gm_member_device.self)
            for (index, entry) in listed.enumerated() { places[index] = entry }
        }
        raw.device_count = UInt32(listed.count)
        raw.more = rest.count > listed.count ? 1 : 0
    }

    // MARK: Passing on the configuration

    /// Asks for a part of a version. Revision 0 means the last one of that term.
    public static func readGroup(term: UInt32, revision: UInt32, offset: Int) -> MemberMessage {
        var message = request(.groupRead)
        (message.raw.group.term, message.raw.group.revision) = (term, revision)
        message.raw.offset = UInt32(clamping: offset)
        return message
    }
    public var readTerm: UInt32 { raw.group.term }
    public var readRevision: UInt32 { raw.group.revision }
    public var readOffset: Int { Int(raw.offset) }

    /// The answer, or nil if nothing of the configuration lies at the offset.
    public static func groupBlock(
        of configuration: Data, signature: Data, revision: UInt32, offset: Int
    ) throws -> MemberMessage? {
        let block = configuration.dropFirst(offset).prefix(blockBytes)
        guard !block.isEmpty else { return nil }
        var message = result(.groupRead)
        message.raw.group.revision = revision
        message.raw.size = UInt32(configuration.count)
        message.raw.block_size = UInt32(block.count)
        try setFixedBytes(&message.raw.signature, to: signature)
        withUnsafeMutableBytes(of: &message.raw.block) { $0.copyBytes(from: block) }
        return message
    }
}

/// Collects a configuration that arrives in blocks. Check the signature of the whole, and
/// whether it may follow the present one, before using it.
public struct GroupReader: Sendable {
    private var raw = gm_group_reader()
    private var collected = Data()

    public init(term: UInt32, revision: UInt32) {
        raw.struct_size = MemoryLayout<gm_group_reader>.size
        (raw.term, raw.revision) = (term, revision)
    }

    public var nextRequest: MemberMessage {
        .readGroup(term: raw.term, revision: raw.revision, offset: Int(raw.received))
    }

    /// Returns the whole and its signature with the last block.
    public mutating func take(_ result: MemberMessage) throws -> (configuration: Data, signature: Data)? {
        // The shared code refuses more than this, so the other end cannot make it grow.
        let size = min(Int(result.raw.size), GroupConfiguration.maximumBytes)
        if collected.count < size { collected.append(Data(count: size - collected.count)) }
        var message = result.raw
        let status = collected.withUnsafeMutableBytes { gm_group_reader_take(&raw, &message, $0.gmMutableBytes) }
        try ProtocolCore.requireOK(status, operation: "gm_group_reader_take")
        return raw.received == raw.size ? (collected, fixedBytes(raw.signature)) : nil
    }
}
