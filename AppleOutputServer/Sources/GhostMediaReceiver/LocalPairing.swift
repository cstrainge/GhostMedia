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
        guard let client = try clients.current() else {
            permit([])
            return nil
        }
        permit(Set(StoppableDevice.allCases).subtracting(try stopped()))
        restoreDesk(of: client)
        let identity = try identity(), groups = try groups()
        // A group that no longer has this Mac is of no use: it has to join again.
        if let group = groups.current?.configuration, group.position(ofPublicKey: identity.publicKey) == nil {
            try groups.forget()
        }
        return MemberConfiguration(server: .init(
            identity: identity, groups: groups, approved: { [client.spkiDigest: client.label] },
            tcpPort: tcpPort, udpPort: udpPort))
    }

    public func status() async throws -> PairingStatus {
        let client = try clients.current()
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

    public func approve(peerID: String, label: String) async throws {
        permit([])
        try groups().forget()  // It joins the group of the computer that is approved now.
        let name = label.trimmingCharacters(in: .whitespacesAndNewlines)
        try clients.approve(
            spkiDigest: digest(from: peerID), label: name.isEmpty ? "the other computer" : name
        )
        try save(stopped: [])  // The routes decide, until the user stops something here.
    }

    public func forget() async throws {
        permit([])
        if let client = try clients.current() { defaults.removeObject(forKey: Self.deskKey(client)) }
        try clients.forget()
        try groups().forget()
    }

    /// Kept for each client by its identity, so a changed name or address changes nothing.
    private static func deskKey(_ client: PairedClient) -> String {
        "desk." + client.spkiDigest.map { String(format: "%02x", $0) }.joined()
    }

    private func restoreDesk(of client: PairedClient) {
        let key = Self.deskKey(client)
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
