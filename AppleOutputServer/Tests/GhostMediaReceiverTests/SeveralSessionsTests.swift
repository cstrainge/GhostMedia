import Foundation
import GhostMediaAppleSecurity
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// A Mac with two paired computers, and a thread for each of three sessions.
private final class Desk {
    let identity: AppleOutputIdentity
    let first, second: ClientIdentity
    let server: ReceiverServer

    init() throws {
        identity = try AppleOutputIdentity.ephemeral()
        first = try ClientIdentity()
        second = try ClientIdentity()
        server = try ReceiverServer(
            configuration: ReceiverConfiguration(
                identity: identity,
                clients: [
                    ReceiverClient(spkiDigest: first.digest), ReceiverClient(spkiDigest: second.digest),
                ],
                tcpPort: 0, udpPort: 0
            ),
            sink: SilentOutput()
        )
        for _ in 0..<3 {
            Thread { [server] in
                while !server.isCancelled { try? server.serveOne(waitingUpTo: .seconds(5)) }
            }.start()
        }
    }
    deinit { server.cancel() }

    func connect(_ key: ClientIdentity) throws -> TLSClient {
        let client = try TLSClient(
            port: server.tcpPort(), identity: key, server: identity.spkiDigest)
        try client.hello()
        #expect(try client.reply() == .responseResult)
        return client
    }
}

private let pcm = #"{"codec":"pcm_s16le","sample_rate_hz":48000,"channels":2,"channel_layout":"stereo","frames_per_packet":240}"#

/// A computer that sends sound, with its own UDP socket.
private final class Speaker {
    let tls: TLSClient
    private let udp: UDPSocket
    private let desk: Desk, key: ClientIdentity
    private let session: Data
    private let macPort: UInt16
    private var id = 1, stream: UInt32 = 0, sequence: UInt64 = 0
    private var keys: DirectionalKeys?

    init(_ desk: Desk, _ key: ClientIdentity) throws {
        (self.desk, self.key) = (desk, key)
        udp = try UDPSocket(port: 0, timeoutMilliseconds: 1_000)
        tls = try TLSClient(port: desk.server.tcpPort(), identity: key, server: desk.identity.spkiDigest)
        try tls.hello(udpPort: udp.localPort())
        let hello = try #require(tls.json()["result"] as? [String: Any])
        let text = try #require(hello["session_id"] as? String)
        session = Data(stride(from: 0, to: text.count, by: 2).map {
            let start = text.index(text.startIndex, offsetBy: $0)
            return UInt8(text[start..<text.index(start, offsetBy: 2)], radix: 16)!
        })
        macPort = UInt16(try #require(hello["udp_port"] as? Int))
        _ = try ask("transport.bind", #","session_id":"\#(text)","udp_port":\#(udp.localPort())"#)
    }

    func ask(_ type: String, _ fields: String = "") throws -> [String: Any] {
        id += 1
        try tls.request(#"{"v":1,"id":\#(id),"type":"\#(type)"\#(fields)}"#)
        return try tls.json()
    }

    /// Opens the stream and proves the path, as Windows does.
    func open() throws {
        let reply = try ask("stream.open", #","kind":"audio","direction":"win_to_apple","playout_target_ms":30,"profile":\#(pcm)"#)
        let result = try #require(reply["result"] as? [String: Any], "\(reply)")
        stream = UInt32(try #require(result["stream_id"] as? Int))
        keys = try ProtocolCore.splitExporterOutput(tls.exporter(context: ProtocolCore.exporterContext(
            ExporterContextInput(
                sessionID: session, streamID: stream, direction: .windowsToApple, keyEpoch: 1,
                senderSPKIDigest: key.digest, receiverSPKIDigest: desk.identity.spkiDigest))))
        try send(.pathChallenge, Data(count: 12))
        let answer = try #require(udp.receive(), "no answer to the challenge").datagram
        #expect(try ProtocolCore.decodeMediaHeader(from: answer).sessionID == [UInt8](session))
    }

    func send(_ kind: MediaKind, _ payload: Data, timestamp: UInt64 = 0) throws {
        let keys = try #require(keys)
        sequence += 1
        let header = MediaHeader(
            kind: kind, sessionID: [UInt8](session), streamID: stream, direction: .windowsToApple,
            keyEpoch: 1, sequence: sequence, mediaTimestamp: timestamp,
            payloadLength: UInt32(payload.count))
        let datagram = try ProtectedMedia.seal(
            header: header, plaintext: payload, key: kind == .audio ? keys.mediaKey : keys.pathKey)
        #expect(udp.send(datagram, host: "127.0.0.1", port: macPort))
    }

    /// Nil if it started, or else the code of the refusal.
    func start() throws -> String? {
        let reply = try ask("stream.start", #","stream_id":\#(stream),"first_media_timestamp":"0""#)
        return (reply["error"] as? [String: Any])?["code"] as? String
    }
    func close() throws { _ = try ask("stream.close", #","stream_id":\#(stream)"#) }
}

@Test func twoComputersHaveSessionsAtTheSameTime() throws {
    let desk = try Desk()
    let one = try desk.connect(desk.first), two = try desk.connect(desk.second)
    for id in 2...4 {
        try one.ping(id: id)
        try two.ping(id: id)
        #expect(try one.reply() == .responseResult)
        #expect(try two.reply() == .responseResult)
    }
    // One leaving does not disturb the other.
    try one.request(#"{"v":1,"id":5,"type":"session.close"}"#)
    #expect(try one.reply() == .responseResult)
    try two.ping(id: 5)
    #expect(try two.reply() == .responseResult)
    // It can come back while the other is still here.
    let again = try desk.connect(desk.first)
    try again.ping(id: 2)
    #expect(try again.reply() == .responseResult)
}

@Test func aRemovedComputerLosesItsSessionAtOnceAndTheOtherKeepsIts() throws {
    let desk = try Desk()
    let one = try desk.connect(desk.first), two = try desk.connect(desk.second)
    let began = ContinuousClock.now
    desk.server.setClients([ReceiverClient(spkiDigest: desk.second.digest)])
    #expect(throws: (any Error).self) { _ = try one.reply() }  // Closed from the other end.
    #expect(ContinuousClock.now - began < .seconds(2))
    try two.ping(id: 2)
    #expect(try two.reply() == .responseResult)
    #expect(throws: (any Error).self) { _ = try desk.connect(desk.first) }
}

@Test func speakersInUseAreBusyForTheNextComputerUntilTheyAreFree() throws {
    let desk = try Desk()
    let one = try Speaker(desk, desk.first), two = try Speaker(desk, desk.second)
    try one.open()
    try two.open()  // Each session answers its own challenge on the shared socket.
    #expect(try one.start() == nil)
    #expect(try two.start() == "RESOURCE_BUSY")
    // The refusal changes nothing for the first, and the second can try again.
    #expect(try one.start() == nil)
    #expect(try two.start() == "RESOURCE_BUSY")
    try one.close()
    #expect(try two.start() == nil)
}

@Test func speakersAreFreeOnceTheirSessionIsLost() throws {
    let desk = try Desk()
    var one: Speaker? = try Speaker(desk, desk.first)
    let two = try Speaker(desk, desk.second)
    try one?.open()
    try two.open()
    #expect(try one?.start() == nil)
    one = nil  // The connection closes without a goodbye.
    var refusal: String? = "RESOURCE_BUSY"
    for _ in 0..<100 where refusal != nil {
        refusal = try two.start()
        if refusal != nil { Thread.sleep(forTimeInterval: 0.01) }
    }
    #expect(refusal == nil)
}

@Test func aLeaseBelongsToOneSessionUntilItIsReleased() {
    let leases = DeviceLeases()
    #expect(leases.take(.camera, for: [1]))
    #expect(leases.take(.camera, for: [1]))
    #expect(!leases.take(.camera, for: [2]))
    #expect(leases.take(.microphone, for: [2]))
    leases.release(.camera, by: [2])  // Not its own, so nothing happens.
    #expect(leases.holds(.camera, [1]))
    leases.release(.camera, by: [1])
    #expect(leases.take(.camera, for: [2]))
}
