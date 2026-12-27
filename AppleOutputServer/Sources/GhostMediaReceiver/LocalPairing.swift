import AVFoundation
import Foundation
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge

/// What the app needs to take part in its group.
public struct MemberConfiguration: Sendable {
    let server: MemberServer.Configuration
}

/// This Mac's identity, the computer that its owner approved, and the group that this Mac has
/// joined through it. All are kept in the Keychain.
public final class LocalPairing: PairingService, @unchecked Sendable {
    private let identities: AppleIdentityManager
    private let clients: PairedClientStore
    private let store: any SecureValueStore
    private let microphone: LiveMicrophone?
    private let camera: LiveCamera?
    private let input: LiveInput?
    private let clipboard: LiveClipboard?
    private let lock = NSLock()
    /// Where the monitors stand is no secret, so it is not in the Keychain.
    private let defaults: UserDefaults
    // Guarded by lock.
    private var cachedIdentity: AppleOutputIdentity?
    private var cachedGroups: GroupHolder?

    public init(
        store: any SecureValueStore = KeychainSecureStore(), microphone: LiveMicrophone? = nil,
        camera: LiveCamera? = nil, input: LiveInput? = nil,
        clipboard: LiveClipboard? = nil, defaults: UserDefaults = .standard
    ) {
        self.store = store
        self.defaults = defaults
        self.microphone = microphone
        self.camera = camera
        self.input = input
        self.clipboard = clipboard
        identities = AppleIdentityManager(store: store)
        clients = PairedClientStore(store: store)
    }

    /// Nil until a computer is approved, so nothing listens before then.
    public func memberConfiguration(
        tcpPort: UInt16 = 51_837, udpPort: UInt16 = 51_838
    ) throws -> MemberConfiguration? {
        let identity = try identity(), groups = try groups(), client = try clients.current()
        // A group that no longer has this Mac is of no use: it has to join again.
        if let group = groups.current?.configuration, group.position(ofPublicKey: identity.publicKey) == nil {
            try groups.forget()
        }
        guard client != nil || groups.current != nil else {
            permit([])
            return nil
        }
        permit(Set(StoppableDevice.allCases).subtracting(try stopped()))
        try restoreDesk(of: client?.spkiDigest ?? otherComputers().first ?? waiting().keys.min { $0.lexicographicallyPrecedes($1) })
        return MemberConfiguration(server: .init(
            identity: identity, groups: groups,
            approved: { [self] in
                // Unreadable data approves nobody.
                if isHub { return (try? waiting()) ?? [:] }
                return client.map { [$0.spkiDigest: $0.label] } ?? [:]
            },
            onAdmitted: { [self] digest in try? changeWaiting { $0[digest] = nil } },
            tcpPort: tcpPort, udpPort: udpPort))
    }

    public func status() async throws -> PairingStatus {
        let client = try clients.current(), group = try groups().current?.configuration
        if isHub, let group {
            let own = try identity().publicKey
            let members = try group.members.filter { $0.publicKey != own }.map {
                PairedComputer(
                    name: $0.label,
                    peerID: try ProtocolCore.peerID(forSPKIDigest: ProtocolCore.spkiDigest(forPublicKey: $0.publicKey)),
                    isWaiting: false)
            }
            let waiting = try waiting().map {
                PairedComputer(name: "New computer", peerID: try ProtocolCore.peerID(forSPKIDigest: $0.key), isWaiting: true)
            }.filter { new in !members.contains { $0.peerID == new.peerID } }
            return try PairingStatus(
                localPeerID: identity().peerID, isHub: true,
                computers: members + waiting.sorted { $0.peerID < $1.peerID })
        }
        // This Mac was the hub, and passed that on.
        if client == nil, let hub = group?.hub {
            return try PairingStatus(
                localPeerID: identity().peerID, pairedLabel: hub.label,
                pairedPeerID: ProtocolCore.peerID(forSPKIDigest: ProtocolCore.spkiDigest(forPublicKey: hub.publicKey)))
        }
        // The group knows what the computer calls itself.
        let name = try client.flatMap { try groups().current?.configuration.member(withSPKIDigest: $0.spkiDigest)?.label }
        return try PairingStatus(
            localPeerID: identity().peerID, pairedLabel: name ?? client?.label,
            pairedPeerID: client.map { try ProtocolCore.peerID(forSPKIDigest: $0.spkiDigest) }
        )
    }

    public func canonicalPeerID(from text: String) async throws -> String {
        try ProtocolCore.peerID(forSPKIDigest: digest(from: text))
    }

    public func approve(peerID: String, as role: PairingRole) async throws {
        let digest = try digest(from: peerID)
        if role == .isHub, isHub { return try changeWaiting { $0[digest] = Self.unnamed } }
        permit([])
        try leave()
        switch role {
        case .joins: try clients.approve(spkiDigest: digest, label: Self.unnamed)
        case .isHub:
            try groups().create(by: identity(), label: ComputerName.current())
            try changeWaiting { $0[digest] = Self.unnamed }
        }
        try save(stopped: [])  // The routes decide, until the user stops something here.
    }

    public func remove(peerID: String) async throws {
        let digest = try digest(from: peerID)
        try changeWaiting { $0[digest] = nil }
        try groups().edit(by: identity()) { draft in
            for member in draft.members where try ProtocolCore.spkiDigest(forPublicKey: member.publicKey) == digest {
                draft.remove(member.publicKey)
            }
        }
        defaults.removeObject(forKey: Self.deskKey(digest))
    }

    public func forget() async throws {
        permit([])
        for digest in try otherComputers() + [clients.current()?.spkiDigest].compactMap(\.self) {
            defaults.removeObject(forKey: Self.deskKey(digest))
        }
        try leave()
    }

    private func leave() throws {
        try changeWaiting { $0 = [:] }
        try clients.forget()
        try groups().forget()
    }

    // MARK: On the hub

    /// Until a computer tells its own name.
    private static let unnamed = "the other computer"
    private static let waitingKey = "hub-approvals"

    private var isHub: Bool {
        guard let hub = try? groups().current?.configuration.hub, let own = try? identity() else { return false }
        return hub.publicKey == own.publicKey
    }

    private func otherComputers() throws -> [Data] {
        let own = try identity().publicKey
        return try groups().current?.configuration.members.filter { $0.publicKey != own }
            .map { try ProtocolCore.spkiDigest(forPublicKey: $0.publicKey) } ?? []
    }

    /// Computers that may join, by SPKI digest.
    private func waiting() throws -> [Data: String] { try lock.withLock { try waitingWhileLocked() } }

    private func changeWaiting(_ change: (inout [Data: String]) -> Void) throws {
        try lock.withLock {
            let before = try waitingWhileLocked()
            var next = before
            change(&next)
            if next != before { try store.set(JSONEncoder().encode(next), for: Self.waitingKey) }
        }
    }

    private func waitingWhileLocked() throws -> [Data: String] {
        guard let data = try store.data(for: Self.waitingKey) else { return [:] }
        return try JSONDecoder().decode([Data: String].self, from: data)
    }

    // MARK: Where the monitors stand

    /// Kept for each client by its identity, so a changed name or address changes nothing.
    private static func deskKey(_ digest: Data) -> String {
        "desk." + digest.map { String(format: "%02x", $0) }.joined()
    }

    private func restoreDesk(of digest: Data?) throws {
        guard let digest else { return }
        let key = Self.deskKey(digest)
        let saved = defaults.data(forKey: key).flatMap {
            try? JSONDecoder().decode(SavedDesk.self, from: $0)
        }
        input?.setDesk(saved ?? SavedDesk()) { [defaults = Defaults(defaults)] desk in
            defaults.value.set(try? JSONEncoder().encode(desk), forKey: key)
        }
    }

    /// UserDefaults is safe to use from any thread, but is not marked so.
    private struct Defaults: @unchecked Sendable {
        let value: UserDefaults
        init(_ value: UserDefaults) { self.value = value }
    }

    public func setStopped(_ device: StoppableDevice, _ isStopped: Bool) async throws {
        if isStopped { permit(device, false) }
        try lock.withLock {
            var all = try stoppedWhileLocked()
            if isStopped { all.insert(device) } else { all.remove(device) }
            try write(all)
        }
        if !isStopped { permit(device, true) }
        // It counts as used again even if macOS does not allow it yet: the others see that state,
        // and it works as soon as macOS does.
        if !isStopped { try await askMacOS(for: device) }
    }

    private func askMacOS(for device: StoppableDevice) async throws {
        switch device {
        case .microphone:
            guard await AVCaptureDevice.requestAccess(for: .audio) else { throw PairingInputError.microphoneBlocked }
        case .camera:
            guard await AVCaptureDevice.requestAccess(for: .video) else { throw PairingInputError.cameraBlocked }
        case .control:
            guard input?.requestAccess() ?? true else { throw PairingInputError.controlBlocked }
        case .clipboard: clipboard?.requestReading()
        }
    }

    private func permit(_ allowed: Set<StoppableDevice>) {
        for device in StoppableDevice.allCases { permit(device, allowed.contains(device)) }
    }

    private func permit(_ device: StoppableDevice, _ isPermitted: Bool) {
        switch device {
        case .microphone: microphone?.setPermitted(isPermitted)
        case .camera: camera?.setPermitted(isPermitted)
        case .control: input?.setPermitted(isPermitted)
        case .clipboard: clipboard?.setPermitted(isPermitted)
        }
    }

    // MARK: What is stopped here

    private static let stoppedKey = "stopped-devices"

    func stopped() throws -> Set<StoppableDevice> { try lock.withLock { try stoppedWhileLocked() } }
    private func save(stopped: Set<StoppableDevice>) throws { try lock.withLock { try write(stopped) } }

    private func write(_ stopped: Set<StoppableDevice>) throws {
        try store.set(JSONEncoder().encode(stopped.sorted { $0.rawValue < $1.rawValue }), for: Self.stoppedKey)
    }

    /// Unreadable data is an error, because it must not start something that was stopped.
    private func stoppedWhileLocked() throws -> Set<StoppableDevice> {
        if let data = try store.data(for: Self.stoppedKey) {
            return Set(try JSONDecoder().decode([StoppableDevice].self, from: data))
        }
        // From 0.2: what its user had not allowed starts as stopped. Those choices are read
        // only this once.
        guard try clients.current() != nil else { return [] }
        let choices: [(StoppableDevice, TrustPermissions)] = [
            (.microphone, .provideMicrophone), (.camera, .provideCamera), (.control, .controlInput),
            (.clipboard, .shareClipboard),
        ]
        let stopped = Set(try choices.filter { try !clients.isAllowed($0.1) }.map(\.0))
        try write(stopped)
        for (_, permission) in choices { try clients.setAllowed(permission, false) }
        return stopped
    }

    private func digest(from text: String) throws -> Data {
        guard let digest = try? ProtocolCore.spkiDigest(forPeerID: text) else {
            throw PairingInputError.invalidPeerID
        }
        guard try digest != identity().spkiDigest else { throw PairingInputError.ownPeerID }
        return digest
    }

    private func groups() throws -> GroupHolder {
        try lock.withLock {
            if let cachedGroups { return cachedGroups }
            let groups = try GroupHolder(store: GroupStore(store: store))
            cachedGroups = groups
            return groups
        }
    }

    /// Serialized, so that concurrent first uses cannot create two identities.
    private func identity() throws -> AppleOutputIdentity {
        try lock.withLock {
            if let cachedIdentity { return cachedIdentity }
            let identity = try identities.loadOrCreate()
            cachedIdentity = identity
            return identity
        }
    }
}
