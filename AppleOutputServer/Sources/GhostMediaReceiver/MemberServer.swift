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
        /// The SPKI digest of the hub that the user approved, and what they called it.
        var hub: Data
        var hubLabel: String
        /// Zero picks a free port.
        var tcpPort: UInt16 = 51_837
        var udpPort: UInt16 = 51_838
    }

    struct Devices: Sendable {
        var list: @Sendable () -> [MemberDevice]
        var microphone: (any MicrophoneSource)?
        var camera: LiveCamera?
        var clipboard: LiveClipboard?
        var input: LiveInput?
    }

    /// A computer that has a session with this one.
    struct Peer: Equatable, Sendable {
        var label: String
        /// The streams whose sound plays here.
        var playing: Set<UInt32> = []
        var metrics = ReceiverMetrics()
    }

    enum Event: Equatable, Sendable {
        /// Runs before the first stream of a session.
        case joined(label: String)
        case left(label: String, why: String)
        case changed
    }

    private let network: MemberNetwork
    private let peersByKey: Peers

    /// What the sessions' threads tell.
    private final class Peers: @unchecked Sendable {
        private let lock = NSLock()
        private var all: [Data: Peer] = [:]
        var values: [Peer] { lock.withLock { all.sorted { $0.key.lexicographicallyPrecedes($1.key) }.map(\.value) } }
        func add(_ key: Data, _ label: String) { lock.withLock { all[key] = Peer(label: label) } }
        func remove(_ key: Data) -> Peer? { lock.withLock { all.removeValue(forKey: key) } }
        /// Says whether anything but the metrics is new.
        func change(_ key: Data, _ body: (inout Peer) -> Void) -> Bool {
            lock.withLock {
                guard var peer = all[key] else { return false }
                let before = peer.playing
                body(&peer)
                all[key] = peer
                return peer.playing != before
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
        network = try MemberNetwork(
            port: configuration.tcpPort,
            configuration: .init(
                identity: identity, udpPort: socket.localPort(),
                start: { link in
                    let key = link.channel.peerKey
                    return MemberStreams(
                        identity: identity, hub: hub,
                        devices: MemberDevices(
                            list: devices.list, microphone: devices.microphone, camera: devices.camera,
                            clipboard: devices.clipboard, input: devices.input, dial: link.dial, keepsShared: true)
                    ) { event in
                        let isNew = peers.change(key) {
                            switch event {
                            case .playing(let id): $0.playing.insert(id)
                            case .silent(let id): $0.playing.remove(id)
                            default: break
                            }
                        }
                        if isNew { onEvent(.changed) }
                    }
                },
                poll: { link, streams in
                    guard let metrics = streams.media?.latestMetrics else { return }
                    _ = peers.change(link.channel.peerKey) { $0.metrics = metrics }
                },
                find: find,
                approved: { [configuration.hub] },
                onVideo: { devices.camera?.attach($0) },
                onInput: { devices.input?.attach($0) },
                onClipboard: { devices.clipboard?.attach($0) },
                onBegin: { key in
                    let group = groups.current?.configuration
                    let label = group?.members.first { $0.publicKey == key }?.label ?? configuration.hubLabel
                    peers.add(key, label)
                    onEvent(.joined(label: label))
                },
                onEnd: { key, why in
                    guard let peer = peers.remove(key) else { return }
                    onEvent(.left(label: peer.label, why: why))
                }),
            groups: groups)
    }

    func port() throws -> UInt16 { try network.port() }
    var peers: [Peer] { peersByKey.values }
    /// Tries to reach the others now, for example because one was found.
    func lookNow() { network.lookNow() }
    /// Says goodbye. Waits for at most two seconds.
    func stop() { network.stop() }
}
