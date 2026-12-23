import Foundation

public struct PairingStatus: Equatable, Sendable {
    /// This Mac's peer ID, for the user to enter on the other computer.
    public let localPeerID: String
    public let pairedLabel: String?
    public let pairedPeerID: String?

    public init(localPeerID: String, pairedLabel: String? = nil, pairedPeerID: String? = nil) {
        self.localPeerID = localPeerID
        self.pairedLabel = pairedLabel
        self.pairedPeerID = pairedPeerID
    }
}

/// Local approval of one Windows client. Nothing here uses the network.
public protocol PairingService: Sendable {
    func status() async throws -> PairingStatus
    /// Returns the canonical ID to show for comparison. Throws `PairingInputError`.
    func canonicalPeerID(from text: String) async throws -> String
    /// Call only after the user has compared and approved the complete ID.
    func approve(peerID: String, label: String) async throws
    func forget() async throws
    /// Remembers whether the paired client may use this Mac's microphone. Allowing it may
    /// show the macOS permission prompt; refusing takes effect at once.
    func setMicrophoneAllowed(_ isAllowed: Bool) async throws
    /// The same for the camera, which is a separate choice.
    func setCameraAllowed(_ isAllowed: Bool) async throws
    /// Remembers whether the paired client may control this Mac. Allowing it may show the
    /// macOS message about Accessibility; refusing takes effect at once.
    func setControlAllowed(_ isAllowed: Bool) async throws
    /// The same for the clipboard, in both directions. Allowing it may make macOS ask whether
    /// this app may read it.
    func setClipboardAllowed(_ isAllowed: Bool) async throws
}

public enum PairingInputError: Error, Equatable, Sendable {
    case invalidPeerID
    case ownPeerID
    case microphoneBlocked
    case cameraBlocked
    case controlBlocked

    public var message: String {
        switch self {
        case .invalidPeerID: "That isn't a complete GhostMedia ID. Copy all 52 characters."
        case .ownPeerID: "That's this server's own ID. Enter the ID shown on the client."
        case .microphoneBlocked:
            "macOS is blocking the microphone. Allow GhostMedia in System Settings > "
                + "Privacy & Security > Microphone, then try again."
        case .cameraBlocked:
            "macOS is blocking the camera. Allow GhostMedia in System Settings > "
                + "Privacy & Security > Camera, then try again."
        case .controlBlocked:
            "macOS has to allow this first. Turn on GhostMedia in System Settings > "
                + "Privacy & Security > Accessibility, then try again."
        }
    }
}

/// Splits a peer ID into groups of four so that people can compare it.
public func groupedPeerID(_ peerID: String) -> String {
    stride(from: 0, to: peerID.count, by: 4)
        .map { String(peerID.dropFirst($0).prefix(4)) }
        .joined(separator: " ")
}
