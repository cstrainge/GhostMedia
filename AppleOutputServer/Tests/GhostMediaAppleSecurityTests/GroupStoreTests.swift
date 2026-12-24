import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

private final class MemoryStore: SecureValueStore, @unchecked Sendable {
    private let lock = NSLock()
    private var values = [String: Data]()
    func data(for key: String) throws -> Data? { lock.withLock { values[key] } }
    func set(_ data: Data, for key: String) throws { lock.withLock { values[key] = data } }
}

private let groupID = Data(repeating: 9, count: 16)

private func signed(
    by hub: AppleOutputIdentity, backup: AppleOutputIdentity? = nil, others: [AppleOutputIdentity] = [],
    term: UInt32 = 1, revision: UInt32 = 1, groupID: Data = groupID
) throws -> SignedGroup {
    var members = [GroupMember(publicKey: hub.publicKey, role: .hub, label: "Hub")]
    if let backup { members.append(GroupMember(publicKey: backup.publicKey, role: .backup, label: "Backup")) }
    members += others.map { GroupMember(publicKey: $0.publicKey, label: "Member") }
    return try SignedGroup(
        signing: GroupConfiguration(groupID: groupID, term: term, revision: revision, members: members), by: hub)
}

@Test func aKeyNamesTheSameComputerInTLSAndInAGroup() throws {
    let identity = try AppleOutputIdentity.ephemeral()
    #expect(try ProtocolCore.spkiDigest(forPublicKey: identity.publicKey) == identity.spkiDigest)
}

@Test func onlyTheApprovedHubLetsAComputerJoin() throws {
    let hub = try AppleOutputIdentity.ephemeral(), mac = try AppleOutputIdentity.ephemeral()
    let stranger = try AppleOutputIdentity.ephemeral()
    let store = GroupStore(store: MemoryStore())
    let first = try signed(by: hub, others: [mac])

    #expect(throws: GroupRefusal.unknownHub) { try store.accept(first) }
    #expect(throws: GroupRefusal.unknownHub) {
        try store.join(signed(by: stranger, others: [mac]), approvedHub: hub.publicKey, ownKey: mac.publicKey)
    }
    #expect(throws: GroupRefusal.notAMember) {
        try store.join(signed(by: hub), approvedHub: hub.publicKey, ownKey: mac.publicKey)
    }
    #expect(try store.current() == nil)
    try store.join(first, approvedHub: hub.publicKey, ownKey: mac.publicKey)
    #expect(try store.current() == first)
    try store.forget()
    #expect(try store.current() == nil)
}

@Test func laterConfigurationsNeedTheHubOrItsBackup() throws {
    let hub = try AppleOutputIdentity.ephemeral(), backup = try AppleOutputIdentity.ephemeral()
    let mac = try AppleOutputIdentity.ephemeral()
    let store = GroupStore(store: MemoryStore())
    let first = try signed(by: hub, backup: backup, others: [mac])
    try store.join(first, approvedHub: hub.publicKey, ownKey: mac.publicKey)

    #expect(try !store.accept(first))
    let second = try signed(by: hub, backup: backup, others: [mac], revision: 2)
    #expect(try store.accept(second))
    #expect(try !store.accept(first))
    #expect(throws: GroupRefusal.unknownHub) { try store.accept(signed(by: mac, others: [hub], term: 2)) }
    #expect(throws: GroupRefusal.unknownHub) {
        try store.accept(signed(by: hub, others: [mac], revision: 3, groupID: Data(repeating: 8, count: 16)))
    }
    #expect(throws: GroupRefusal.unknownHub) { try store.accept(signed(by: backup, others: [mac], revision: 3)) }

    let takeover = try signed(by: backup, others: [mac], term: 2)
    #expect(try store.accept(takeover))
    #expect(try store.last(ofTerm: 1) == second && store.last(ofTerm: 2) == takeover)
    #expect(try store.last(ofTerm: 3) == nil)
}

@Test func aChangedByteOrSignatureIsRefused() throws {
    let hub = try AppleOutputIdentity.ephemeral()
    let group = try signed(by: hub)
    var bytes = group.bytes, signature = group.signature
    bytes[27] ^= 2  // The revision.
    signature[0] ^= 1
    #expect(throws: GroupRefusal.invalid) { try SignedGroup(bytes: bytes, signature: group.signature) }
    #expect(throws: GroupRefusal.invalid) { try SignedGroup(bytes: group.bytes, signature: signature) }
    // Only the hub that a configuration names can sign it.
    #expect(throws: AppleCryptoError.self) {
        try SignedGroup(signing: group.configuration, by: .ephemeral())
    }
}
