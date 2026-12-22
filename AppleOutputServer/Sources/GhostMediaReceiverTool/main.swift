#if os(macOS)
import Foundation
import GhostMediaAudio
import GhostMediaReceiver

// Plays one Windows stream through the system-default output, then exits.

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data("error: \(message)\n".utf8))
    exit(1)
}

@Sendable func log(_ message: String) {
    print(message)
    fflush(stdout)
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
    let server = try ReceiverServer(
        configuration: .phase3Test(tcpPort: listenPort, udpPort: udpPort),
        sink: PausableSink(output, isPaused: isMuted),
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
