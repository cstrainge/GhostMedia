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

    /// False once capture has ended for any reason, including a withdrawn permission.
    /// Muting does not end capture.
    var isRunning: Bool { get }

    /// Begins capture and returns the timestamp of the first packet, which is later than
    /// every packet delivered before. Changes nothing if already running.
    func start(deliver: @escaping @Sendable (MicrophonePacket) -> Void) throws -> UInt64

    /// Ends capture, so that macOS shows the microphone as off.
    func stop()
}
