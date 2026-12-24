import Foundation
import GhostMediaAppleSecurity
import Testing

@testable import GhostMediaReceiver

/// Hands a connection from the acceptor's thread to the test.
private final class Arrival: @unchecked Sendable {
    private let lock = NSLock()
    private var connection: SecureConnection?
    func set(_ new: SecureConnection) { lock.withLock { connection = new } }
    func wait() -> SecureConnection? {
        for _ in 0..<400 {
            if let connection = lock.withLock({ connection }) { return connection }
            Thread.sleep(forTimeInterval: 0.005)
        }
        return nil
    }
}

@Test func thisMacCanOpenAConnectionToo() throws {
    let here = try AppleOutputIdentity.ephemeral(), there = try AppleOutputIdentity.ephemeral()
    let stranger = try AppleOutputIdentity.ephemeral(), spare = try AppleOutputIdentity.ephemeral()
    let listener = try TCPSocket.listen(port: 0, timeoutMilliseconds: 2_000)
    let port = try listener.localPort()
    let arrival = Arrival()
    let acceptor = ConnectionAcceptor(
        listener: listener, identity: there, allowedSPKIDigests: { [here.spkiDigest, spare.spkiDigest] },
        timeoutMilliseconds: 2_000, onInput: { arrival.set($0) }
    )
    Thread { _ = acceptor.nextSession(waitingUpTo: .seconds(10)) }.start()
    defer { acceptor.cancel() }

    func open(as identity: AppleOutputIdentity, expecting digests: Data...) throws -> SecureConnection {
        try SecureConnection(
            connectingTo: "127.0.0.1", port: port, identity: identity, allowedSPKIDigests: digests,
            timeoutMilliseconds: 2_000
        )
    }

    // Another computer answers at that address: nothing is sent to it.
    #expect(throws: (any Error).self) { try open(as: here, expecting: stranger.spkiDigest) }

    // It may be any of several computers, and then we learn which.
    let mine = try open(as: here, expecting: spare.spkiDigest, there.spkiDigest)
    #expect(mine.host == "127.0.0.1" && mine.peerSPKIDigest == there.spkiDigest)
    try mine.tls.sendAll(ConnectionAcceptor.inputMagic + Data("hello".utf8))
    let theirs = try #require(arrival.wait())
    #expect(theirs.peerSPKIDigest == here.spkiDigest)
    #expect(try theirs.read(count: 9) == ConnectionAcceptor.inputMagic + Data("hello".utf8))
    try theirs.tls.sendAll(Data("answer".utf8))
    #expect(try mine.read(count: 6) == Data("answer".utf8))
    // Both ends agree on the secret that the media keys come from.
    let context = Data(repeating: 7, count: 32)
    #expect(try mine.tls.exporter(context: context) == theirs.tls.exporter(context: context))

    // The other end refuses a key that it does not know. TLS 1.3 tells us with the first read.
    #expect(throws: (any Error).self) {
        let refused = try open(as: stranger, expecting: there.spkiDigest)
        try refused.tls.sendAll(ConnectionAcceptor.inputMagic)
        _ = try refused.read(count: 1)
    }
}

@Test func connectingToNobodyFails() throws {
    let identity = try AppleOutputIdentity.ephemeral()
    let port: UInt16
    do { port = try TCPSocket.listen(port: 0, timeoutMilliseconds: 100).localPort() }
    #expect(throws: (any Error).self) {
        try SecureConnection(
            connectingTo: "127.0.0.1", port: port, identity: identity,
            allowedSPKIDigests: [identity.spkiDigest], timeoutMilliseconds: 500
        )
    }
}
