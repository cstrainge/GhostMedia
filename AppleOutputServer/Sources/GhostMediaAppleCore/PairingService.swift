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

/// What the user of this Mac can stop here, whatever the routes say.
public enum StoppableDevice: String, CaseIterable, Codable, Sendable {
    case microphone, camera, control, clipboard
}

/// Local approval of one Windows client. Nothing here uses the network.
public protocol PairingService: Sendable {
    func status() async throws -> PairingStatus
    /// Returns the canonical ID to show for comparison. Throws `PairingInputError`.
    func canonicalPeerID(from text: String) async throws -> String
    /// Call only after the user has compared and approved the complete ID.
    func approve(peerID: String, label: String) async throws
    func forget() async throws
    /// Stops something on this Mac for everyone, or lets the routes use it again. Remembered
    /// across restarts. Stopping takes effect at once; using it again may make macOS ask.
    func setStopped(_ device: StoppableDevice, _ isStopped: Bool) async throws
}

public enum PairingInputError: Error, Equatable, Sendable {
    case invalidPeerID
    case ownPeerID
    case microphoneBlocked
    case cameraBlocked
    case controlBlocked

    /// As the lists in System Settings show it. A trial version has a name of its own.
    public static var appName: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleName") as? String ?? "GhostMedia"
    }

    public var message: String {
        switch self {
        case .invalidPeerID: "That isn't a complete GhostMedia ID. Copy all 52 characters."
        case .ownPeerID: "That's this computer's own ID. Enter the one shown on the other computer."
        case .microphoneBlocked:
            "macOS is blocking the microphone. Allow \(Self.appName) in System Settings > "
                + "Privacy & Security > Microphone."
        case .cameraBlocked:
            "macOS is blocking the camera. Allow \(Self.appName) in System Settings > "
                + "Privacy & Security > Camera."
        case .controlBlocked:
            "macOS has to allow this first. Turn on \(Self.appName) in System Settings > "
                + "Privacy & Security > Accessibility."
        }
    }
}

/// Splits a peer ID into groups of four so that people can compare it.
public func groupedPeerID(_ peerID: String) -> String {
    stride(from: 0, to: peerID.count, by: 4)
        .map { String(peerID.dropFirst($0).prefix(4)) }
        .joined(separator: " ")
}
