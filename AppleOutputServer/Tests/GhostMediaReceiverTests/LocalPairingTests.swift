import Foundation
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import GhostMediaReceiver
import Testing

private final class MemoryStore: SecureValueStore, @unchecked Sendable {
    private let lock = NSLock()
    private var values = [String: Data]()
    func data(for key: String) throws -> Data? { lock.withLock { values[key] } }
    func set(_ data: Data, for key: String) throws { lock.withLock { values[key] = data } }
}

@Test
func nothingIsAcceptedUntilAClientIsApproved() async throws {
    let store = MemoryStore()
    let pairing = LocalPairing(store: store)
    let own = try await pairing.status().localPeerID
    #expect(try pairing.receiverConfiguration() == nil)
    await #expect(throws: PairingInputError.ownPeerID) {
        try await pairing.approve(peerID: own, label: "")
    }
    await #expect(throws: PairingInputError.invalidPeerID) {
        try await pairing.approve(peerID: "abc", label: "")
    }
    #expect(try pairing.receiverConfiguration() == nil)

    let client = try AppleOutputIdentity.ephemeral()
    try await pairing.approve(peerID: groupedPeerID(client.peerID), label: " ")
    // A new instance stands for the next launch.
    let relaunched = LocalPairing(store: store)
    let configuration = try #require(try relaunched.receiverConfiguration())
    #expect(configuration.clients.map(\.spkiDigest) == [client.spkiDigest])
    #expect(configuration.clients.first?.label == "Windows client")
    #expect(try await relaunched.status().localPeerID == own)

    try await pairing.forget()
    #expect(try relaunched.receiverConfiguration() == nil)
}

@Test
func controlIsAChoiceOfItsOwn() async throws {
    let store = MemoryStore()
    let clients = PairedClientStore(store: store)
    let pairing = LocalPairing(store: store)
    let client = try AppleOutputIdentity.ephemeral()
    try await pairing.approve(peerID: client.peerID, label: "PC")
    #expect(try !clients.isAllowed(.controlInput))
    try clients.setAllowed(.provideCamera, true)
    try await pairing.setControlAllowed(true)
    #expect(try clients.isAllowed(.controlInput) && clients.isAllowed(.provideCamera))
    #expect(try !clients.isAllowed(.provideMicrophone))
    try clients.setAllowed(.provideCamera, false)
    #expect(try clients.isAllowed(.controlInput))
    #expect(try !clients.isAllowed(.shareClipboard))
    try await pairing.setClipboardAllowed(true)
    #expect(try clients.isAllowed(.shareClipboard) && clients.isAllowed(.controlInput))
    // Pairing again starts from nothing.
    try await pairing.approve(peerID: client.peerID, label: "PC")
    #expect(try !clients.isAllowed(.controlInput) && !clients.isAllowed(.shareClipboard))
}
