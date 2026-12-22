import CoreGraphics
import Foundation
import GhostMediaInput
import GhostMediaProtocolBridge
import os

// Started by the app, which says on standard input what it holds down. When the app ends for
// any reason, the input ends too, and whatever is still held is released.

/// Writes what would be released to a file, for tests.
private final class Recorder: InputInjector {
    private(set) var lines: [String] = []
    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {}
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {}
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int) {
        lines.append("\(button) \(isDown)")
    }
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) { lines.append("\(key) \(isDown)") }
}

// What stops the app from a terminal must not stop this first.
signal(SIGHUP, SIG_IGN)
signal(SIGINT, SIG_IGN)

let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")
let recording = CommandLine.arguments.count == 3 && CommandLine.arguments[1] == "--record"
    ? CommandLine.arguments[2] : nil
// Ask now, while the app that has the permission is still there.
let mayRelease = CGPreflightPostEventAccess()
let events = MacInputEvents.live()

var inputs = HeldInputs()
var buffer = [UInt8](repeating: 0, count: 256)
while true {
    let count = read(STDIN_FILENO, &buffer, buffer.count)
    if count < 0, errno == EINTR { continue }
    guard count > 0 else { break }
    inputs.receive(buffer.prefix(count))
}

let position = CGEvent(source: nil)?.location ?? .zero
if let recording {
    let recorder = Recorder()
    inputs.releaseAll(with: recorder, at: position)
    try recorder.lines.joined(separator: "\n").write(
        toFile: recording, atomically: true, encoding: .utf8)
} else if inputs.count > 0 {
    let count = inputs.count
    inputs.releaseAll(with: events, at: position)
    log.notice("""
        the app ended with \(count) held; the guard released them, allowed: \
        \(mayRelease ? "yes" : "no", privacy: .public)
        """)
    usleep(200_000)  // Let macOS take the events before this process is gone.
}
