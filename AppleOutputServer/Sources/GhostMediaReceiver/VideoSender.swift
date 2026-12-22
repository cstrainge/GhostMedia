import CoreVideo
import Foundation
import GhostMediaProtocolBridge
import GhostMediaVideo

/// Encodes pictures and sends them on one video connection. When the network falls behind,
/// it skips pictures before encoding, so little is ever waiting and no keyframe is needed.
final class VideoSender: @unchecked Sendable {
    struct Statistics: Equatable, Sendable {
        var sentFrames = 0
        /// Pictures not encoded because the network had fallen behind.
        var skippedPictures = 0
        var sentBytes = 0
    }

    /// Pictures being encoded, waiting, or being sent. The socket holds about as much again.
    private static let maximumInFlight = 2
    /// The client gives up after 3 seconds without a frame.
    private static let repeatSeconds = 0.9

    private let send: (Data) throws -> Void
    private let condition = NSCondition()
    private let encoding = NSLock()

    // Guarded by condition.
    private var waiting: [EncodedVideoFrame] = []
    private var inFlight = 0
    private var isCancelled = false
    private var counts = Statistics()

    // Guarded by encoding.
    private var encoder: VideoEncoder!
    private var lastPicture: CVPixelBuffer
    private var lastTime: UInt64 = 0

    init(profile: VideoProfile, send: @escaping (Data) throws -> Void) throws {
        self.send = send
        lastPicture = try blackPicture(profile)
        encoder = try VideoEncoder(profile: profile) { [weak self] in self?.encoded($0) }
    }

    var statistics: Statistics { condition.withLock { counts } }

    /// Sends until cancelled or the connection fails. Until the camera delivers a picture
    /// this sends black, and if it pauses, the last picture again.
    func run() {
        defer { cancel() }
        submit(nil, time: hostMicroseconds())
        var quietPeriods = 0
        while true {
            guard let frame = next() else {
                quietPeriods += 1
                guard !condition.withLock({ isCancelled }), quietPeriods < 3 else { return }
                submit(nil, time: hostMicroseconds())
                continue
            }
            quietPeriods = 0
            guard let header = try? ProtocolCore.videoFrameHeader(
                isKeyframe: frame.isKeyframe, length: frame.annexB.count,
                captureMicroseconds: frame.captureMicroseconds
            ), (try? send(header + frame.annexB)) != nil else { return }
            condition.withLock {
                inFlight -= 1
                counts.sentFrames += 1
                counts.sentBytes += header.count + frame.annexB.count
            }
        }
    }

    /// A nil picture repeats the last one.
    func submit(_ picture: CVPixelBuffer?, time: UInt64) {
        let isAccepted = condition.withLock { () -> Bool in
            guard !isCancelled else { return false }
            guard inFlight < Self.maximumInFlight else {
                counts.skippedPictures += 1
                return false
            }
            inFlight += 1
            return true
        }
        guard isAccepted else { return }
        encoding.withLock {
            if let picture { lastPicture = picture }
            lastTime = max(time, lastTime + 1)  // A repeat may carry a later time than this one.
            do {
                try encoder.encode(lastPicture, captureMicroseconds: lastTime)
            } catch {
                encoded(nil)
            }
        }
    }

    func requestKeyframe() { encoding.withLock { encoder.requestKeyframe() } }

    func cancel() {
        condition.withLock {
            isCancelled = true
            condition.broadcast()
        }
    }

    private func encoded(_ frame: EncodedVideoFrame?) {
        condition.withLock {
            if let frame { waiting.append(frame) } else { inFlight -= 1 }
            condition.signal()
        }
    }

    /// Nil when cancelled, or after a while with nothing to send.
    private func next() -> EncodedVideoFrame? {
        let deadline = Date(timeIntervalSinceNow: Self.repeatSeconds)
        condition.lock()
        defer { condition.unlock() }
        while waiting.isEmpty, !isCancelled, condition.wait(until: deadline) {}
        return isCancelled || waiting.isEmpty ? nil : waiting.removeFirst()
    }
}
