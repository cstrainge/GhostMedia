#if os(macOS)
import Foundation
import GhostMediaAppleSecurity
import GhostMediaAudio
import GhostMediaReceiver

// Plays one Windows stream through the system-default output, then exits.

// The public Phase 3 lab identities, matching the harness and the Windows tools.
// They protect nothing and are used only with --phase3-test.
let testServerID = UUID(uuidString: "01234567-89ab-cdef-0123-456789abcdef")!
let testApplePrivateKey = Data([
    0xa2, 0x8b, 0x45, 0x19, 0xde, 0x70, 0x36, 0xc4, 0x5f, 0x0d, 0x91, 0x2a, 0x68, 0xb7, 0xe3, 0x54,
    0x9c, 0x21, 0xf6, 0x80, 0x3b, 0xad, 0x47, 0xd2, 0x75, 0x0e, 0x6a, 0x98, 0xc5, 0x14, 0xbf, 0x62,
])
let testWindowsPrivateKey = Data([
    0x01, 0x72, 0x65, 0x9f, 0x44, 0x3a, 0x8c, 0xd1, 0x20, 0x6e, 0x55, 0x11, 0x93, 0x27, 0xba, 0x6f,
    0x32, 0xe8, 0x09, 0x4c, 0xa1, 0x7d, 0xf0, 0x58, 0x6b, 0xc3, 0x16, 0x84, 0x2d, 0x97, 0x3e, 0xfa,
])

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data("error: \(message)\n".utf8))
    exit(1)
}

@Sendable func log(_ message: String) {
    print(message)
    fflush(stdout)
}

/// Discards audio instead of playing it, while the real device keeps time.
final class MutedSink: PlayoutSink {
    private let output: AppleAudioOutput
    private let silence = [Float](repeating: 0, count: 16_384)
    init(_ output: AppleAudioOutput) { self.output = output }
    var route: AudioOutputRoute? { output.route }
    var bufferedFrames: Int { output.bufferedFrames }
    var underflowEvents: UInt64 { output.underflowEvents }
    func beginPlayout(epoch: UInt64) -> Bool { output.beginPlayout(epoch: epoch) }
    func write(_ samples: UnsafeBufferPointer<Float>, epoch: UInt64) -> AudioWriteResult {
        silence.withUnsafeBufferPointer {
            output.write(UnsafeBufferPointer(rebasing: $0.prefix(samples.count)), epoch: epoch)
        }
    }
}

let usage = """
usage: GhostMediaReceiverTool --listen <port> --phase3-test [--udp-port <port>] \
[--wait-seconds <n>] [--mute]
--phase3-test uses public lab identities; use it only on a private network.
"""

var listenPort: UInt16?
var udpPort: UInt16 = 51_838
var waitSeconds = 600
var isTest = false
var isMuted = false
var arguments = CommandLine.arguments.dropFirst()
while let argument = arguments.popFirst() {
    switch argument {
    case "--phase3-test": isTest = true
    case "--mute": isMuted = true
    case "--listen", "--udp-port":
        guard let port = arguments.popFirst().flatMap({ UInt16($0) }), port != 0 else { fail(usage) }
        if argument == "--listen" { listenPort = port } else { udpPort = port }
    case "--wait-seconds":
        guard let value = arguments.popFirst().flatMap({ Int($0) }), (1...86_400).contains(value)
        else { fail(usage) }
        waitSeconds = value
    default: fail(usage)
    }
}
guard let listenPort, isTest else { fail(usage) }

@Sendable func summary(_ metrics: ReceiverMetrics) -> String {
    var parts = ["packets \(metrics.audioPackets)", "dropped \(metrics.droppedDatagrams)"]
    if let playout = metrics.playout {
        parts += [
            "concealed \(playout.jitter.concealedPackets)",
            "late \(playout.jitter.latePackets)",
            "reprimes \(playout.jitter.reprimes + playout.unstableReprimes)",
            String(
                format: "buffer %.1f/%.1f ms", playout.bufferedMilliseconds, playout.targetMilliseconds
            ),
            String(format: "drift %+.0f ppm", playout.driftPPM),
        ]
    }
    parts += [
        "underflows \(metrics.outputUnderflows)",
        "path replies \(metrics.challengesAnswered)",
        "feedback \(metrics.feedbackSent)",
    ]
    return parts.joined(separator: ", ")
}

do {
    let output = try AppleAudioOutput { log("output: \($0)") }
    output.start()
    let client = try AppleOutputIdentity.phase3TestIdentity(privateKeyRaw: testWindowsPrivateKey)
    let server = try ReceiverServer(
        configuration: ReceiverConfiguration(
            identity: .phase3TestIdentity(privateKeyRaw: testApplePrivateKey, serverID: testServerID),
            clientSPKIDigest: client.spkiDigest,
            tcpPort: listenPort,
            udpPort: udpPort
        ),
        sink: isMuted ? MutedSink(output) : output,
        onEvent: { log("session: \($0)") }
    )
    log("listening on TCP \(listenPort) and UDP \(udpPort)\(isMuted ? ", muted" : "")")

    let timer = DispatchSource.makeTimerSource(queue: .global())
    timer.schedule(deadline: .now() + 5, repeating: 5)
    timer.setEventHandler { @Sendable in
        let metrics = server.metrics
        if metrics.audioPackets > 0 { log(summary(metrics)) }
    }
    timer.resume()

    let result = Result { try server.serveOne(waitingUpTo: .seconds(waitSeconds)) }
    timer.cancel()
    output.stop()
    log("final: \(summary(server.metrics))")
    try result.get()
} catch {
    fail("\(error)")
}
#else
print("GhostMediaReceiverTool supports macOS only")
#endif
