import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaProtocolBridge

/// This computer in its group: its sessions, and the devices that it has for the others. It runs
/// from the moment it is made until `stop`. Safe to use from any thread.
final class MemberServer: @unchecked Sendable {
    struct Configuration: Sendable {
        var identity: AppleOutputIdentity
        var groups: GroupHolder
        /// Computers outside the group that the user approved, by SPKI digest, and what they
        /// called them: the hub to join, or on a hub those that may join.
        var approved: @Sendable () -> [Data: String]
        /// On a hub, once such a computer is a member with its first routes. It must no longer be
        /// in `approved`, or it would come back after the user removes it.
        var onAdmitted: @Sendable (Data) -> Void = { _ in }
        /// Zero picks a free port.
        var tcpPort: UInt16 = 51_837
        var udpPort: UInt16 = 51_838
    }

    struct Devices: Sendable {
        var list: @Sendable () -> [MemberDevice]
        var name: @Sendable () -> String = ComputerName.current
        var microphone: (any MicrophoneSource)?
        var camera: LiveCamera?
        var clipboard: LiveClipboard?
        var input: LiveInput?
        /// Feeds the device that provides sound.
        var sound: (any SoundSource)?
    }

    /// A computer that has a session with this one.
    struct Peer: Equatable, Sendable {
        var label: String
        /// The streams whose sound plays here.
        var playing: Set<UInt32> = []
        var metrics = ReceiverMetrics()
        /// Nil until it has been read.
        var devices: MemberDeviceList?
    }

    enum Event: Equatable, Sendable {
        /// Runs before the first stream of a session.
        case joined(label: String)
        case left(label: String, why: String)
        case changed
        /// What the routes need from this computer, so that macOS can ask its user for it.
        case needs(Set<DeviceKind>)
    }

    /// What others may use here, from the routes of a configuration.
    static func needs(of key: Data, in group: GroupConfiguration?) -> Set<DeviceKind> {
        guard let group, let own = group.position(ofPublicKey: key) else { return [] }
        return Set(group.routes.compactMap {
            switch $0.kind {
            case .input: $0.to == own ? .input : nil
            case .microphone, .camera, .clipboard: $0.from == own ? $0.kind : nil
            case .sound, .screen: nil
            }
        })
    }

    private let network: MemberNetwork
    private let peersByKey: Peers
    private let groups: GroupHolder
    private let ownKey: Data
    private let described: @Sendable () -> MemberDeviceList
    private let identity: AppleOutputIdentity
    private let needsChanged: @Sendable () -> Void

    /// What the sessions' threads tell.
    private final class Peers: @unchecked Sendable {
        private let lock = NSLock()
        private var all: [Data: Peer] = [:]
        private var lists: [Data: MemberDeviceList] = [:]  // Also of those that have left.
        func list(_ key: Data) -> MemberDeviceList? { lock.withLock { lists[key] } }
        var values: [Peer] { lock.withLock { all.sorted { $0.key.lexicographicallyPrecedes($1.key) }.map(\.value) } }
        func value(_ key: Data) -> Peer? { lock.withLock { all[key] } }
        func add(_ key: Data, _ label: String) { lock.withLock { all[key] = Peer(label: label) } }
        func remove(_ key: Data) -> Peer? { lock.withLock { all.removeValue(forKey: key) } }
        /// Says whether anything but the metrics is new.
        func change(_ key: Data, _ body: (inout Peer) -> Void) -> Bool {
            lock.withLock {
                guard var peer = all[key] else { return false }
                let before = (peer.playing, peer.devices, peer.label)
                body(&peer)
                all[key] = peer
                if let devices = peer.devices { lists[key] = devices }
                return (peer.playing, peer.devices, peer.label) != before
            }
        }
    }

    /// `find` says where members may be, and `onEvent` runs on a session's thread.
    init(
        _ configuration: Configuration, sink: any PlayoutSink, devices: Devices,
        find: @escaping @Sendable () -> [MemberNetwork.Address], onEvent: @escaping @Sendable (Event) -> Void
    ) throws {
        let socket = try UDPSocket(port: configuration.udpPort, timeoutMilliseconds: MediaHub.pollMilliseconds)
        let hub = MediaHub(socket: socket, sink: sink)
        let peers = Peers()
        peersByKey = peers
        let (identity, groups) = (configuration.identity, configuration.groups)
        (self.groups, ownKey) = (groups, identity.publicKey)
        described = {
            MemberDevices(
                list: devices.list, name: devices.name, microphone: devices.microphone, camera: devices.camera,
                clipboard: devices.clipboard, input: devices.input
            ).described
        }
        try groups.takeOver(by: identity)  // If the app ended before it could.
        if groups.current?.configuration.hub?.publicKey == identity.publicKey {
            _ = try? groups.edit(by: identity) { $0.rename(identity.publicKey, to: devices.name()) }
        }
        self.identity = identity
        needsChanged = { onEvent(.needs(Self.needs(of: identity.publicKey, in: groups.current?.configuration))) }
        network = try MemberNetwork(
            port: configuration.tcpPort,
            configuration: .init(
                identity: identity, udpPort: socket.localPort(),
                start: { link in
                    let key = link.channel.peerKey
                    return MemberStreams(
                        identity: identity, hub: hub,
                        devices: MemberDevices(
                            list: devices.list, name: devices.name, microphone: devices.microphone, camera: devices.camera,
                            clipboard: devices.clipboard, input: devices.input, sound: devices.sound, dial: link.dial,
                            keepsShared: true)
                    ) { event in
                        let isNew = peers.change(key) {
                            switch event {
                            case .playing(let id): $0.playing.insert(id)
                            case .silent(let id): $0.playing.remove(id)
                            case .devices(let list): ($0.devices, $0.label) = (list, list.name)
                            default: break
                            }
                        }
                        // Without storage it stays a member, and tries again at the next start.
                        if event == .groupChanged {
                            _ = try? groups.takeOver(by: identity)
                            onEvent(.needs(Self.needs(of: identity.publicKey, in: groups.current?.configuration)))
                        }
                        // The hub writes down what a computer calls itself.
                        if case .devices(let list) = event,
                            groups.current?.configuration.hub?.publicKey == identity.publicKey {
                            Self.settle(key, list, own: devices.list(), configuration)
                            onEvent(.needs(Self.needs(of: identity.publicKey, in: groups.current?.configuration)))
                        }
                        if isNew { onEvent(.changed) }
                    }
                },
                poll: { link, streams in
                    guard let metrics = streams.media?.latestMetrics else { return }
                    _ = peers.change(link.channel.peerKey) { $0.metrics = metrics }
                },
                find: find,
                approved: { Array(configuration.approved().keys) },
                admit: { key in
                    guard groups.current?.configuration.hub?.publicKey == identity.publicKey else { return false }
                    let digest = try ProtocolCore.spkiDigest(forPublicKey: key)
                    let label = configuration.approved()[digest]
                    try groups.edit(by: identity) { draft in
                        if let label { draft.add(key, label: label) }
                    }
                    return groups.current?.configuration.position(ofPublicKey: key) != nil
                },
                onVideo: { devices.camera?.attach($0) },
                onInput: { devices.input?.attach($0) },
                onClipboard: { devices.clipboard?.attach($0) },
                onBegin: { key in
                    let group = groups.current?.configuration
                    let label = group?.members.first { $0.publicKey == key }?.label
                        ?? (try? ProtocolCore.spkiDigest(forPublicKey: key)).flatMap { configuration.approved()[$0] }
                        ?? "Computer"
                    peers.add(key, label)
                    onEvent(.joined(label: label))
                    onEvent(.needs(Self.needs(of: identity.publicKey, in: group)))
                },
                onEnd: { key, why in
                    guard let peer = peers.remove(key) else { return }
                    onEvent(.left(label: peer.label, why: why))
                }),
            groups: groups)
    }

    /// On the hub, for a computer that has told what it has: writes down its name, and makes the
    /// first routes if it is new. Its approval lasts until then, so that a restart in between
    /// loses nothing.
    private static func settle(
        _ key: Data, _ list: MemberDeviceList, own: [MemberDevice], _ configuration: Configuration
    ) {
        let identity = configuration.identity
        guard let digest = try? ProtocolCore.spkiDigest(forPublicKey: key) else { return }
        let isNew = configuration.approved()[digest] != nil
        do {
            try configuration.groups.edit(by: identity) { draft in
                draft.rename(key, to: list.name)
                if isNew, draft.member(key) != nil {
                    draft.addStartingRoutes(hub: identity.publicKey, own, other: key, list.devices)
                }
            }
            if isNew { configuration.onAdmitted(digest) }
        } catch {}  // While the hub moves. The next list tries again.
    }

    func change(_ seen: RoutingStatus, adding: [GroupRoute], removing: [GroupRoute]) throws {
        try groups.change(seen.rules.group, adding: adding, removing: removing, by: identity)
        needsChanged()
    }

    func port() throws -> UInt16 { try network.port() }
    var peers: [Peer] { peersByKey.values }
    func peer(_ key: Data) -> Peer? { peersByKey.value(key) }
    /// For the routing screen.
    func routing() -> RoutingStatus? {
        guard let group = groups.current?.configuration, let own = group.position(ofPublicKey: ownKey) else {
            return nil
        }
        return RoutingStatus(
            rules: RouteRules(group: group, known: group.members.map { member in
                if member.publicKey == ownKey { return .init(isReached: true, list: described()) }
                return .init(
                    isReached: peersByKey.value(member.publicKey) != nil, list: peersByKey.list(member.publicKey))
            }), own: own)
    }
    /// Tries to reach the others now, for example because one was found.
    func lookNow() { network.lookNow() }
    /// Says goodbye. Waits for at most two seconds.
    func stop() { network.stop() }
}
