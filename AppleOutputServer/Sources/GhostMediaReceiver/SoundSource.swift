import Foundation
import GhostMediaAudio

/// What apps play to this computer's virtual speakers. A driver will provide it. Safe to use
/// from any thread.
protocol SoundSource: AnyObject, Sendable {
    /// Delivers packets of 240 stereo frames of signed 16-bit little-endian PCM at 48 kHz, with
    /// timestamps that begin at 0 for each listener. Replaces a listener with the same name.
    func start(for listener: String, deliver: @escaping @Sendable (MicrophonePacket) -> Void)
    func stop(for listener: String)
}

/// Stands in for the virtual speakers until there is a driver: a quiet melody, which plays only
/// while somebody listens.
final class MelodySource: SoundSource, @unchecked Sendable {
    static let framesPerPacket = 240
    private static let rate = 48_000.0
    private static let framesPerNote = 14_400  // 0.3 s
    private static let notes = [261.63, 329.63, 392.0, 523.25, 440.0, 392.0, 329.63, 293.66]
    private static let loudness = 0.06

    private struct Listener {
        var next: UInt64 = 0
        let deliver: @Sendable (MicrophonePacket) -> Void
    }
    private let lock = NSLock()
    private var listeners: [String: Listener] = [:]  // Guarded by lock.
    private var isRunning = false  // The same.

    func start(for listener: String, deliver: @escaping @Sendable (MicrophonePacket) -> Void) {
        let isFirst = lock.withLock { () -> Bool in
            listeners[listener] = Listener(deliver: deliver)
            defer { isRunning = true }
            return !isRunning
        }
        guard isFirst else { return }
        let thread = Thread { [self] in play() }
        thread.name = "GhostMedia melody"
        thread.qualityOfService = .userInteractive
        thread.start()
    }

    func stop(for listener: String) { lock.withLock { _ = listeners.removeValue(forKey: listener) } }

    var isPlaying: Bool { lock.withLock { isRunning } }

    private func play() {
        var frame = 0
        var next = DispatchTime.now().uptimeNanoseconds
        while true {
            let payload = Self.packet(at: frame)
            frame += Self.framesPerPacket
            let due = lock.withLock { () -> [(MicrophonePacket, @Sendable (MicrophonePacket) -> Void)] in
                guard !listeners.isEmpty else {
                    isRunning = false
                    return []
                }
                return listeners.keys.map { name in
                    defer { listeners[name]!.next += UInt64(Self.framesPerPacket) }
                    return (MicrophonePacket(timestamp: listeners[name]!.next, payload: payload), listeners[name]!.deliver)
                }
            }
            guard !due.isEmpty else { return }
            for (packet, deliver) in due { deliver(packet) }
            next += 5_000_000
            let now = DispatchTime.now().uptimeNanoseconds
            if next > now { Thread.sleep(forTimeInterval: Double(next - now) / 1e9) }
            else if now - next > 100_000_000 { next = now }  // After sleep, do not catch up.
        }
    }

    /// Each note fades in and out, so that nothing clicks.
    static func packet(at first: Int) -> Data {
        var data = Data(capacity: framesPerPacket * 4)
        for frame in first..<(first + framesPerPacket) {
            let place = frame % framesPerNote
            let pitch = notes[(frame / framesPerNote) % notes.count]
            let fade = min(1, Double(min(place, framesPerNote - place)) / 960)
            let value = sin(2 * .pi * pitch * Double(place) / rate) * fade * loudness
            let sample = UInt16(bitPattern: Int16(value * 32_767))
            for _ in 0..<2 { data.append(UInt8(sample & 0xff)); data.append(UInt8(sample >> 8)) }
        }
        return data
    }
}
