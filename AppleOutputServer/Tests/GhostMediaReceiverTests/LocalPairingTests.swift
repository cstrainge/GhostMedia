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
        try await pairing.approve(peerID: own, as: .joins)
    }
    await #expect(throws: PairingInputError.invalidPeerID) {
        try await pairing.approve(peerID: "abc", as: .joins)
    }
    #expect(try pairing.memberConfiguration() == nil)

    let client = try AppleOutputIdentity.ephemeral()
    try await pairing.approve(peerID: groupedPeerID(client.peerID), as: .joins)
    // A new instance stands for the next launch.
    let relaunched = LocalPairing(store: store)
    let configuration = try #require(try relaunched.memberConfiguration())
    #expect(configuration.server.approved() == [client.spkiDigest: "the other computer"])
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
    try await pairing.approve(peerID: client.peerID, as: .joins)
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
    try await relaunched.approve(peerID: client.peerID, as: .joins)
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
    try await pairing.approve(peerID: AppleOutputIdentity.ephemeral().peerID, as: .joins)
    try await pairing.setStopped(.control, true)
    #expect(input.deviceState == .stopped && input.status.statusText == "Stopped")
    await #expect(throws: PairingInputError.controlBlocked) { try await pairing.setStopped(.control, false) }
    #expect(try pairing.stopped().isEmpty)
    #expect(input.deviceState == .notPermitted && input.status.statusText == "Needs permission from macOS")
    access.isGranted = true
    #expect(input.deviceState == .ready && input.status.statusText == "Ready")
}

@Test func aMacMadeTheHubKeepsItsGroupAndItsApprovals() async throws {
    let store = MemoryStore(), other = try AppleOutputIdentity.ephemeral(), third = try AppleOutputIdentity.ephemeral()
    let pairing = LocalPairing(store: store)
    try await pairing.approve(peerID: other.peerID, as: .isHub)
    var status = try await pairing.status()
    #expect(status.isHub && status.isPaired && status.pairedPeerID == nil)
    #expect(status.computers.map(\.peerID) == [other.peerID] && status.computers.allSatisfy(\.isWaiting))

    // After a restart it still listens, and adds to the same group.
    let relaunched = LocalPairing(store: store)
    let server = try #require(try relaunched.memberConfiguration()).server
    #expect(server.approved().keys.sorted { $0.hashValue < $1.hashValue } == [other.spkiDigest])
    let group = try #require(server.groups.current?.configuration.groupID)
    try await relaunched.approve(peerID: third.peerID, as: .isHub)
    #expect(server.approved().count == 2 && server.groups.current?.configuration.groupID == group)

    // One that has joined is there by its name, and is not approved any more.
    try server.groups.edit(by: server.identity) { $0.add(other.publicKey, label: "PC") }
    server.onAdmitted(other.spkiDigest)
    status = try await relaunched.status()
    #expect(status.computers.map(\.name) == ["PC", "New computer"] && status.computers.map(\.isWaiting) == [false, true])
    #expect(status.summary == "This computer is the hub for PC")
    try await relaunched.remove(peerID: other.peerID)
    try await relaunched.remove(peerID: third.peerID)
    #expect(try await relaunched.status().computers.isEmpty && server.approved().isEmpty)

    // Joining another group ends this one.
    try await relaunched.approve(peerID: other.peerID, as: .joins)
    status = try await relaunched.status()
    #expect(!status.isHub && status.pairedPeerID == other.peerID && server.groups.current == nil)
    try await relaunched.forget()
    #expect(try relaunched.memberConfiguration() == nil)
}
