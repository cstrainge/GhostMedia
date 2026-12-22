#if os(macOS)
import Foundation
import GhostMediaAudio

// Plays a locally generated tone or silence through the system-default output.

struct Options {
    var frequency = 440.0
    var gain = 0.1
    var seconds = 5.0
    var targetMilliseconds = 30.0
}

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}

let usage = """
usage: GhostMediaAudioProbe [--tone <hz>] [--gain <0..1>] [--silence] \
[--seconds <n>] [--target-ms <15..90>]
"""

func parseOptions() -> Options {
    var options = Options()
    var arguments = CommandLine.arguments.dropFirst()
    func number(_ range: ClosedRange<Double>) -> Double {
        guard let text = arguments.popFirst(), let value = Double(text), range.contains(value) else {
            fail(usage)
        }
        return value
    }
    while let argument = arguments.popFirst() {
        switch argument {
        case "--tone": options.frequency = number(20...20_000)
        case "--gain": options.gain = number(0...1)
        case "--silence": options.gain = 0
        case "--seconds": options.seconds = number(0.1...86_400)
        // The output ring holds 100 ms, so leave room for one top-up.
        case "--target-ms": options.targetMilliseconds = number(15...90)
        default: fail(usage)
        }
    }
    return options
}

let options = parseOptions()
let output: AppleAudioOutput
do {
    output = try AppleAudioOutput { print("output: \($0)") }
} catch {
    fail("could not create output: \(error)")
}
if case .unavailable(let error) = output.start() { fail("no usable output: \(error)") }

let deadline = ContinuousClock.now + .seconds(options.seconds)
var route: AudioOutputRoute?
var primed = false
var phase = 0.0

while ContinuousClock.now < deadline {
    if case .running(let current) = output.state {
        if current != route {
            route = current
            primed = false
        }
        let target = Int(current.sampleRate * options.targetMilliseconds / 1_000)
        let missing = target - output.bufferedFrames
        if missing > 0 {
            var samples = [Float](repeating: 0, count: missing * 2)
            for frame in 0..<missing {
                let value = Float(sin(phase) * options.gain)
                samples[frame * 2] = value
                samples[frame * 2 + 1] = value
                phase += 2 * .pi * options.frequency / current.sampleRate
                if phase >= 2 * .pi { phase -= 2 * .pi }
            }
            let result = samples.withUnsafeBufferPointer { output.write($0, epoch: current.epoch) }
            if result == .invalidBlock { fail("output rejected a block") }
            if result == .written, !primed { primed = output.beginPlayout(epoch: current.epoch) }
        }
    }
    Thread.sleep(forTimeInterval: 0.002)
}

let statistics = output.statistics
output.stop()
print("""
callbacks: \(statistics.callbacks)
rendered frames: \(statistics.renderedFrames)
underflows: \(statistics.underflowEvents) (\(statistics.underflowFrames) frames)
overflow frames: \(statistics.overflowFrames)
""")
if statistics.renderedFrames == 0 { fail("no audio was rendered") }
#else
print("GhostMediaAudioProbe supports macOS only")
#endif
