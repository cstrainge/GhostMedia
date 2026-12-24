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
        microphone?.setPermitted(try clients.isAllowed(.provideMicrophone))
        camera?.setPermitted(try clients.isAllowed(.provideCamera))
        input?.setPermitted(try clients.isAllowed(.controlInput))
        clipboard?.setPermitted(try clients.isAllowed(.shareClipboard))
        guard let client = try clients.current() else { return nil }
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
        return try PairingStatus(
            localPeerID: identity().peerID, pairedLabel: client?.label,
            pairedPeerID: client.map { try ProtocolCore.peerID(forSPKIDigest: $0.spkiDigest) }
        )
    }

    public func canonicalPeerID(from text: String) async throws -> String {
        try ProtocolCore.peerID(forSPKIDigest: digest(from: text))
    }

    public func approve(peerID: String, label: String) async throws {
        microphone?.setPermitted(false)  // Pairing never grants any of these.
        camera?.setPermitted(false)
        input?.setPermitted(false)
        clipboard?.setPermitted(false)
        try groups().forget()  // It joins the group of the computer that is approved now.
        let name = label.trimmingCharacters(in: .whitespacesAndNewlines)
        try clients.approve(
            spkiDigest: digest(from: peerID), label: name.isEmpty ? "Windows client" : name
        )
    }

    public func forget() async throws {
        microphone?.setPermitted(false)
        camera?.setPermitted(false)
        input?.setPermitted(false)
        clipboard?.setPermitted(false)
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

    public func setMicrophoneAllowed(_ isAllowed: Bool) async throws {
        guard isAllowed else {
            microphone?.setPermitted(false)
            return try clients.setAllowed(.provideMicrophone, false)
        }
        guard await AVCaptureDevice.requestAccess(for: .audio) else {
            throw PairingInputError.microphoneBlocked
        }
        try clients.setAllowed(.provideMicrophone, true)
        microphone?.setPermitted(true)
    }

    public func setCameraAllowed(_ isAllowed: Bool) async throws {
        guard isAllowed else {
            camera?.setPermitted(false)
            return try clients.setAllowed(.provideCamera, false)
        }
        guard await AVCaptureDevice.requestAccess(for: .video) else {
            throw PairingInputError.cameraBlocked
        }
        try clients.setAllowed(.provideCamera, true)
        camera?.setPermitted(true)
    }

    public func setControlAllowed(_ isAllowed: Bool) async throws {
        guard isAllowed else {
            input?.setPermitted(false)
            return try clients.setAllowed(.controlInput, false)
        }
        guard input?.requestAccess() ?? true else { throw PairingInputError.controlBlocked }
        try clients.setAllowed(.controlInput, true)
        input?.setPermitted(true)
    }

    public func setClipboardAllowed(_ isAllowed: Bool) async throws {
        if !isAllowed { clipboard?.setPermitted(false) }
        try clients.setAllowed(.shareClipboard, isAllowed)
        guard isAllowed else { return }
        clipboard?.setPermitted(true)
        clipboard?.requestReading()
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
