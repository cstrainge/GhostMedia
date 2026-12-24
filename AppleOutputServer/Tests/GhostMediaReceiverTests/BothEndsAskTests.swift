import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// One end of a connection on which both ends ask, as 0.3 will do. It has one request open at
/// a time and answers the other's in between, all on one thread.
private struct Peer {
    static let blockBytes = 3_072
    let connection: SecureConnection
    let own: Data  // What the other end fetches from here.
    private(set) var fetched = Data()
    private(set) var largestMessage = 0

    init(_ connection: SecureConnection, own: Data) { (self.connection, self.own) = (connection, own) }

    private mutating func send(_ object: [String: Any]) throws {
        let data = try JSONSerialization.data(
            withJSONObject: object, options: [.sortedKeys, .withoutEscapingSlashes])
        largestMessage = max(largestMessage, data.count)
        try connection.tls.sendAll(ProtocolCore.encodeControlFrame(String(decoding: data, as: UTF8.self)))
    }
    private mutating func ask() throws {
        try send(["v": 2, "id": fetched.count / Self.blockBytes + 1, "type": "group.read", "offset": fetched.count])
    }

    /// Fetches `size` bytes and serves as many.
    mutating func run(size: Int) throws {
        var decoder = ControlFrameDecoder(), bytes = [UInt8](repeating: 0, count: 4_096)
        decoder.append(connection.take(count: connection.received.count) ?? Data())
        var served = 0
        let deadline = ContinuousClock.now + .seconds(10)
        try ask()
        while true {
            guard ContinuousClock.now < deadline else { throw ReceiverError.timedOut }
            while let payload = try decoder.nextPayload() {
                let message = try #require(JSONSerialization.jsonObject(with: payload) as? [String: Any])
                if let result = message["result"] as? [String: Any] {
                    let text = try #require(result["data"] as? String)
                    fetched.append(try #require(Data(base64Encoded: text)))
                    if fetched.count < size { try ask() }
                } else {
                    let offset = try #require(message["offset"] as? Int), id = try #require(message["id"] as? Int)
                    let block = own.dropFirst(offset).prefix(Self.blockBytes)
                    served += block.count
                    try send(["v": 2, "id": id, "type": "result", "result": [
                        "size": own.count, "data": block.base64EncodedString(),
                        "signature": Data(repeating: 0xff, count: 64).base64EncodedString(),
                    ]])
                }
            }
            guard fetched.count < size || served < own.count else { break }
            let count = try connection.tls.receive(into: &bytes, waitingUpTo: 200)
            decoder.append(Data(bytes.prefix(count)))
        }
    }
}

private final class Outcome: @unchecked Sendable {
    let done = DispatchSemaphore(value: 0)
    var peer: Result<Peer, any Error>?
}

@Test func bothEndsFetchTheLargestConfigurationOnOneConnection() throws {
    let here = try AppleOutputIdentity.ephemeral(), there = try AppleOutputIdentity.ephemeral()
    let listener = try TCPSocket.listen(port: 0, timeoutMilliseconds: 2_000)
    let port = try listener.localPort()
    let size = 40 + 256 * 100 + 1_024 * 24 + 255 * 20
    // All ones becomes nothing but slashes in base64, the worst case for JSON.
    let first = Data(repeating: 0xff, count: size)
    let second = Data((0..<size).map { UInt8(truncatingIfNeeded: $0 &* 31 &+ $0 >> 8) })

    let acceptor = ConnectionAcceptor(
        listener: listener, identity: there, allowedSPKIDigests: { [here.spkiDigest] },
        timeoutMilliseconds: 2_000)
    defer { acceptor.cancel() }
    let outcome = Outcome()
    Thread {
        outcome.peer = Result {
            guard let connection = acceptor.nextSession(waitingUpTo: .seconds(5)) else {
                throw ReceiverError.timedOut
            }
            _ = try connection.read(count: 4)
            var peer = Peer(connection, own: second)
            try peer.run(size: size)
            return peer
        }
        outcome.done.signal()
    }.start()
    let connection = try SecureConnection(
        connectingTo: "127.0.0.1", port: port, identity: here, allowedSPKIDigests: [there.spkiDigest],
        timeoutMilliseconds: 2_000)
    try connection.tls.sendAll(Data([0, 0, 0, 0]))  // Stands for the hello.
    var peer = Peer(connection, own: first)
    try peer.run(size: size)
    #expect(outcome.done.wait(timeout: .now() + 10) == .success)
    let other = try #require(outcome.peer).get()
    #expect(peer.fetched == second && other.fetched == first)
    #expect(peer.largestMessage < 8_192 && other.largestMessage < 8_192)
}
