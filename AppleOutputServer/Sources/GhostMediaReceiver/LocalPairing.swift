import AVFoundation
import Foundation
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge

/// This Mac's identity and its one approved client, both kept in the Keychain.
public final class LocalPairing: PairingService, @unchecked Sendable {
    private let identities: AppleIdentityManager
    private let clients: PairedClientStore
    private let microphone: LiveMicrophone?
    private let camera: LiveCamera?
    private let input: LiveInput?
    private let lock = NSLock()
    private var cachedIdentity: AppleOutputIdentity?  // Guarded by lock.

    public init(
        store: any SecureValueStore = KeychainSecureStore(), microphone: LiveMicrophone? = nil,
        camera: LiveCamera? = nil, input: LiveInput? = nil
    ) {
        self.microphone = microphone
        self.camera = camera
        self.input = input
        identities = AppleIdentityManager(store: store)
        clients = PairedClientStore(store: store)
    }

    /// Nil until a client is approved, so nothing listens before then.
    public func receiverConfiguration(
        tcpPort: UInt16 = 51_837, udpPort: UInt16 = 51_838
    ) throws -> ReceiverConfiguration? {
        microphone?.setPermitted(try clients.isAllowed(.provideMicrophone))
        camera?.setPermitted(try clients.isAllowed(.provideCamera))
        input?.setPermitted(try clients.isAllowed(.controlInput))
        guard let client = try clients.current() else { return nil }
        return try ReceiverConfiguration(
            identity: identity(), clientSPKIDigest: client.spkiDigest,
            clientLabel: client.label, tcpPort: tcpPort, udpPort: udpPort
        )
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
        let name = label.trimmingCharacters(in: .whitespacesAndNewlines)
        try clients.approve(
            spkiDigest: digest(from: peerID), label: name.isEmpty ? "Windows client" : name
        )
    }

    public func forget() async throws {
        microphone?.setPermitted(false)
        camera?.setPermitted(false)
        input?.setPermitted(false)
        try clients.forget()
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

    private func digest(from text: String) throws -> Data {
        guard let digest = try? ProtocolCore.spkiDigest(forPeerID: text) else {
            throw PairingInputError.invalidPeerID
        }
        guard try digest != identity().spkiDigest else { throw PairingInputError.ownPeerID }
        return digest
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
