import Foundation
import GhostMediaCore
import GhostMediaProtocolBridge
import GhostMediaRuntime

/// A configuration that the hub it names has signed. Whether that hub may change this
/// group is a separate question, which `GroupStore` answers.
public struct SignedGroup: Equatable, Sendable {
    /// The bytes that were signed. They are stored and passed on unchanged.
    public let bytes: Data
    public let signature: Data
    public let configuration: GroupConfiguration
    public let version: GroupVersion

    public init(bytes: Data, signature: Data) throws {
        let status = bytes.withUnsafeBytes { bytes in
            signature.withUnsafeBytes { gm_runtime_group_verify(view(bytes), view($0)) }
        }
        guard status == GM_OK, let configuration = try? GroupConfiguration(decoding: bytes) else {
            throw GroupRefusal.invalid
        }
        (self.bytes, self.signature) = (bytes, signature)
        self.configuration = configuration
        version = try configuration.version()
    }

    /// For the hub. Store the result before sending it to anyone.
    public init(signing configuration: GroupConfiguration, by hub: AppleOutputIdentity) throws {
        let bytes = try configuration.encoded()
        try self.init(bytes: bytes, signature: try hub.sign(group: bytes))
    }
}

/// Why a configuration was not accepted. The raw values go into `session.close`.
public enum GroupRefusal: String, Error, Sendable {
    case invalid = "group_invalid"
    case unknownHub = "group_unknown_hub"
    case notAMember = "group_not_a_member"
}

/// Keeps the group's configuration, and the last one of every earlier term for members that
/// missed a takeover. The hub's signature protects it, so it is checked again on reading.
public struct GroupStore: Sendable {
    private struct Stored: Codable {
        let configuration: Data
        let signature: Data
    }
    private static let key = "group"
    private let store: any SecureValueStore

    public init(store: any SecureValueStore = KeychainSecureStore()) { self.store = store }

    /// Nil for a computer without a group.
    public func current() throws -> SignedGroup? { try load(Self.key) }

    /// The last configuration of this group that was in use during an earlier term.
    public func last(ofTerm term: UInt32) throws -> SignedGroup? {
        guard let current = try current() else { return nil }
        if current.version.term == term { return current }
        guard let earlier = try load(Self.key(ofTerm: term)), earlier.version.groupID == current.version.groupID
        else { return nil }
        return earlier
    }

    /// Accepts one for the group that this computer is in, and says whether it is a new one.
    /// It may no longer contain this computer.
    @discardableResult
    public func accept(_ next: SignedGroup) throws -> Bool {
        guard let current = try current() else { throw GroupRefusal.unknownHub }
        guard current.version.groupID == next.version.groupID else { throw GroupRefusal.unknownHub }
        guard current.version.isOlder(than: next.version) else { return false }
        do { try current.configuration.checkNext(next.configuration) } catch { throw GroupRefusal.unknownHub }
        if current.version.term != next.version.term {
            try save(current, for: Self.key(ofTerm: current.version.term))
        }
        try save(next, for: Self.key)
        return true
    }

    /// Accepts a computer's first one, from the hub that its user has just approved.
    public func join(_ first: SignedGroup, approvedHub: Data, ownKey: Data) throws {
        guard first.configuration.hub?.publicKey == approvedHub else { throw GroupRefusal.unknownHub }
        guard first.configuration.position(ofPublicKey: ownKey) != nil else { throw GroupRefusal.notAMember }
        try save(first, for: Self.key)
    }

    /// Keeps the first one of a group that this computer has just made.
    func found(_ first: SignedGroup) throws { try save(first, for: Self.key) }

    /// Only when the owner leaves the group or this computer was removed from it.
    public func forget() throws { try store.set(Data(), for: Self.key) }

    private static func key(ofTerm term: UInt32) -> String { "group-term-\(term)" }

    private func save(_ group: SignedGroup, for key: String) throws {
        let stored = Stored(configuration: group.bytes, signature: group.signature)
        try store.set(PropertyListEncoder().encode(stored), for: key)
    }

    private func load(_ key: String) throws -> SignedGroup? {
        guard let data = try store.data(for: key), !data.isEmpty else { return nil }
        guard let stored = try? PropertyListDecoder().decode(Stored.self, from: data),
            let group = try? SignedGroup(bytes: stored.configuration, signature: stored.signature)
        else { throw SecureStoreError.invalidStoredValue(key) }
        return group
    }
}

private func view(_ bytes: UnsafeRawBufferPointer) -> gm_bytes {
    gm_bytes(data: bytes.bindMemory(to: UInt8.self).baseAddress, size: bytes.count)
}

/// The configuration that this computer has applied, shared by all its sessions. Safe to use
/// from any thread.
public final class GroupHolder: @unchecked Sendable {
    private let store: GroupStore
    private let lock = NSLock()
    private var applied: SignedGroup?  // Guarded by lock, as is every use of the store.

    public init(store: GroupStore) throws {
        self.store = store
        applied = try store.current()
    }

    public var current: SignedGroup? { lock.withLock { applied } }

    /// What this computer can pass on. Revision 0 means the last one of that term.
    public func find(term: UInt32, revision: UInt32) throws -> SignedGroup? {
        try lock.withLock {
            let last = try applied?.version.term == term ? applied : store.last(ofTerm: term)
            return revision == 0 || last?.version.revision == revision ? last : nil
        }
    }

    /// Accepts a later one, or the first one from the hub that the user has just approved.
    /// Says whether it is new here.
    @discardableResult
    public func accept(_ next: SignedGroup, from peer: Data, ownKey: Data) throws -> Bool {
        try lock.withLock {
            let isNew: Bool
            if applied == nil {
                try store.join(next, approvedHub: peer, ownKey: ownKey)
                isNew = true
            } else {
                isNew = try store.accept(next)
            }
            if isNew { applied = next }
            return isNew
        }
    }

    /// Stores what this computer signed itself, before anybody can read it here. Nil changes nothing.
    func replace(_ next: (SignedGroup?) throws -> SignedGroup?) throws -> Bool {
        try lock.withLock {
            guard let next = try next(applied) else { return false }
            if applied == nil { try store.found(next) } else { try store.accept(next) }
            applied = next
            return true
        }
    }

    public func forget() throws {
        try lock.withLock {
            try store.forget()
            applied = nil
        }
    }
}
