import Foundation
import GhostMediaProtocolBridge

public struct PairedClient: Codable, Equatable, Sendable {
    /// Chosen on this Mac, never taken from the network.
    public let label: String
    public let spkiDigest: Data
    public let approvedAt: Date
}

public enum PairedClientError: Error, Equatable, Sendable {
    case notPaired
}

/// The one Windows client this Mac accepts. The trust record decides; this entry only
/// remembers which record is in use and what the user called it.
public struct PairedClientStore: Sendable {
    private static let key = "paired-client"
    private static let permissions: TrustPermissions = [.connect, .receiveSystemAudio, .viewStatus]

    private let store: any SecureValueStore
    private let trust: AppleTrustStore

    public init(store: any SecureValueStore = KeychainSecureStore()) {
        self.store = store
        trust = AppleTrustStore(store: store)
    }

    /// Nil if nothing is paired or its trust was revoked.
    public func current() throws -> PairedClient? {
        guard let client = try stored(),
              try trust.authorizes(peerSPKIDigest: client.spkiDigest, permission: .connect),
              try trust.authorizes(peerSPKIDigest: client.spkiDigest, permission: .receiveSystemAudio)
        else { return nil }
        return client
    }

    /// Call only after the user has compared the full peer ID and approved it.
    public func approve(spkiDigest: Data, label: String) throws {
        let previous = try stored()
        try trust.approve(peerSPKIDigest: spkiDigest, permissions: Self.permissions)
        let client = PairedClient(label: label, spkiDigest: spkiDigest, approvedAt: Date())
        try store.set(JSONEncoder().encode(client), for: Self.key)
        if let previous, previous.spkiDigest != spkiDigest {
            try trust.revoke(peerSPKIDigest: previous.spkiDigest)
        }
    }

    /// Whether the owner approved the microphone, camera or control for the client that is
    /// paired now.
    public func isAllowed(_ permission: TrustPermissions) throws -> Bool {
        guard let client = try current() else { return false }
        return try trust.authorizes(peerSPKIDigest: client.spkiDigest, permission: permission)
    }

    /// Call only for an explicit choice by the owner. Each permission is separate. Pairing
    /// never grants one, and pairing again clears them all.
    public func setAllowed(_ permission: TrustPermissions, _ isAllowed: Bool) throws {
        guard let client = try current() else { throw PairedClientError.notPaired }
        var permissions = Self.permissions
        for other in [
            TrustPermissions.provideMicrophone, .provideCamera, .controlInput, .shareClipboard,
        ]
        where try other == permission ? isAllowed : self.isAllowed(other) {
            permissions.insert(other)
        }
        try trust.approve(peerSPKIDigest: client.spkiDigest, permissions: permissions)
    }

    public func forget() throws {
        if let client = try stored() { try trust.revoke(peerSPKIDigest: client.spkiDigest) }
    }

    private func stored() throws -> PairedClient? {
        guard let data = try store.data(for: Self.key) else { return nil }
        guard let client = try? JSONDecoder().decode(PairedClient.self, from: data) else {
            throw SecureStoreError.invalidStoredValue(Self.key)
        }
        return client
    }
}
