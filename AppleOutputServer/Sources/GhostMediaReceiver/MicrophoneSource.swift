import Foundation
import GhostMediaAudio

/// Captures this Mac's microphone for one client. Called from the control thread, except
/// that `stop` may come from any thread.
///
/// The source enforces the owner's permission and mute itself: when either changes, it
/// stops delivering at once, without waiting for the client.
public protocol MicrophoneSource: AnyObject, Sendable {
    /// The owner's remembered `provide_microphone` decision.
    var isPermitted: Bool { get }
    /// How many times permission has changed from refused to allowed.
    var grantCount: Int { get }

    /// False once capture has ended for this session, for any reason, including a withdrawn
    /// permission. Muting does not end capture.
    func isRunning(for sessionID: Data) -> Bool

    /// Begins capture for a session and returns the timestamp of its first packet, which is
    /// later than every packet delivered before. Changes nothing if that already runs. The
    /// device is opened once for all sessions.
    func start(
        for sessionID: Data, deliver: @escaping @Sendable (MicrophonePacket) -> Void
    ) throws -> UInt64

    /// Ends capture for a session. After the last one macOS shows the microphone as off.
    func stop(for sessionID: Data)
    /// Ends it for all.
    func stop()
}

/// What a client that negotiated the microphone must be told before its next response.
enum MicrophoneNotice: Equatable {
    case stopped(reason: String)
    case permitted
}

/// Finds those notices, oldest change first, even if permission was withdrawn and
/// restored since the last look.
struct MicrophoneNotices {
    private var seenGrants: Int

    init(grantCount: Int) { seenGrants = grantCount }

    mutating func next(
        isStarted: Bool, isRunning: Bool, isPermitted: Bool, grantCount: Int
    ) -> [MicrophoneNotice] {
        let isNewGrant = grantCount != seenGrants
        seenGrants = grantCount
        var notices: [MicrophoneNotice] = []
        if isStarted, !isRunning {
            let isWithdrawn = !isPermitted || isNewGrant
            notices.append(.stopped(reason: isWithdrawn ? "permission_withdrawn" : "capture_ended"))
        }
        if isNewGrant, isPermitted { notices.append(.permitted) }
        return notices
    }
}
