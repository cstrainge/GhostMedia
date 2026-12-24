import Foundation
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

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
    #expect(try pairing.memberConfiguration() == nil)
    await #expect(throws: PairingInputError.ownPeerID) {
        try await pairing.approve(peerID: own, label: "")
    }
    await #expect(throws: PairingInputError.invalidPeerID) {
        try await pairing.approve(peerID: "abc", label: "")
    }
    #expect(try pairing.memberConfiguration() == nil)

    let client = try AppleOutputIdentity.ephemeral()
    try await pairing.approve(peerID: groupedPeerID(client.peerID), label: " ")
    // A new instance stands for the next launch.
    let relaunched = LocalPairing(store: store)
    let configuration = try #require(try relaunched.memberConfiguration())
    #expect(configuration.server.approved() == [client.spkiDigest: "Windows client"])
    #expect(try await relaunched.status().localPeerID == own)

    try await pairing.forget()
    #expect(try relaunched.memberConfiguration() == nil)
}

@Test
func aNewPairingStopsNothingAndAStopSurvivesARestart() async throws {
    let store = MemoryStore()
    let client = try AppleOutputIdentity.ephemeral()
    let clipboard = LiveClipboard(pasteboard: SharedBoard())
    let pairing = LocalPairing(store: store, clipboard: clipboard)
    #expect(try pairing.memberConfiguration() == nil && !clipboard.isPermitted)
    try await pairing.approve(peerID: client.peerID, label: "PC")
    #expect(try pairing.memberConfiguration() != nil && clipboard.isPermitted)
    try await pairing.setStopped(.clipboard, true)
    #expect(!clipboard.isPermitted)

    let next = LiveClipboard(pasteboard: SharedBoard())
    let relaunched = LocalPairing(store: store, clipboard: next)
    #expect(try relaunched.memberConfiguration() != nil && !next.isPermitted)
    #expect(try relaunched.stopped() == [.clipboard])
    try await relaunched.setStopped(.clipboard, false)
    #expect(try next.isPermitted && relaunched.stopped().isEmpty)
    // Pairing again starts from nothing, and without a pairing nothing is usable.
    try await relaunched.setStopped(.control, true)
    try await relaunched.approve(peerID: client.peerID, label: "PC")
    #expect(try relaunched.stopped().isEmpty)
    try await relaunched.forget()
    #expect(try !next.isPermitted && relaunched.memberConfiguration() == nil)
}

@Test
func whatWasOffInTheOldVersionStartsAsStopped() async throws {
    let store = MemoryStore()
    let clients = PairedClientStore(store: store)
    try clients.approve(spkiDigest: AppleOutputIdentity.ephemeral().spkiDigest, label: "PC")
    try clients.setAllowed(.provideMicrophone, true)
    try clients.setAllowed(.shareClipboard, true)
    let pairing = LocalPairing(store: store)
    _ = try pairing.memberConfiguration()
    #expect(try pairing.stopped() == [.camera, .control])
    // The old choices are gone, and are never read again.
    #expect(try !clients.isAllowed(.provideMicrophone) && !clients.isAllowed(.shareClipboard))
    #expect(try LocalPairing(store: store).stopped() == [.camera, .control])
}

private final class Access: @unchecked Sendable { var isGranted = false }

@Test func oneClickUsesControlAgainEvenBeforeMacOSAllowsIt() async throws {
    let access = Access()
    let mac = SharedMac()
    let input = LiveInput(
        injector: mac, environment: mac, requestAccess: { access.isGranted }, hasAccess: { access.isGranted })
    let pairing = LocalPairing(store: MemoryStore(), input: input)
    try await pairing.approve(peerID: AppleOutputIdentity.ephemeral().peerID, label: "PC")
    try await pairing.setStopped(.control, true)
    #expect(input.deviceState == .stopped && input.status.statusText == "Control stopped")
    await #expect(throws: PairingInputError.controlBlocked) { try await pairing.setStopped(.control, false) }
    #expect(try pairing.stopped().isEmpty)
    #expect(input.deviceState == .notPermitted && input.status.statusText == "Control needs permission from macOS")
    access.isGranted = true
    #expect(input.deviceState == .ready && input.status.statusText == "Control ready")
}
