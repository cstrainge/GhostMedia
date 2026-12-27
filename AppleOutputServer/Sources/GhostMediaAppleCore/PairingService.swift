import Foundation

public struct PairingStatus: Equatable, Sendable {
    /// This Mac's peer ID, for the user to enter on the other computer.
    public let localPeerID: String
    /// The hub that this computer has joined, or is to join.
    public let pairedLabel: String?
    public let pairedPeerID: String?
    /// This computer is the hub of its group.
    public let isHub: Bool
    /// On the hub: the others in its group, and those that may join.
    public let computers: [PairedComputer]

    public init(
        localPeerID: String, pairedLabel: String? = nil, pairedPeerID: String? = nil, isHub: Bool = false,
        computers: [PairedComputer] = []
    ) {
        self.localPeerID = localPeerID
        self.pairedLabel = pairedLabel
        self.pairedPeerID = pairedPeerID
        self.isHub = isHub
        self.computers = computers
    }

    public var isPaired: Bool { isHub || pairedPeerID != nil }
    /// In one line, for the status window.
    public var summary: String {
        if !isHub { return pairedLabel.map { "Paired with \($0)" } ?? "Not paired with a computer yet" }
        let names = computers.filter { !$0.isWaiting }.map(\.name)
        return names.isEmpty ? "This computer is the hub. No other computer has joined yet."
            : "This computer is the hub for \(names.formatted(.list(type: .and)))"
    }
}

public struct PairedComputer: Equatable, Identifiable, Sendable {
    public let name: String
    public let peerID: String
    /// Approved, but it has not joined yet.
    public let isWaiting: Bool
    public var id: String { peerID }

    public init(name: String, peerID: String, isWaiting: Bool) {
        (self.name, self.peerID, self.isWaiting) = (name, peerID, isWaiting)
    }
}

/// Which part this computer takes in a new pairing. The other one takes the other part.
public enum PairingRole: CaseIterable, Sendable {
    case joins, isHub
}

/// What the user of this Mac can stop here, whatever the routes say.
public enum StoppableDevice: String, CaseIterable, Codable, Sendable {
    case microphone, camera, control, clipboard
}

/// Local approval of other computers. Nothing here uses the network.
public protocol PairingService: Sendable {
    func status() async throws -> PairingStatus
    /// Returns the canonical ID to show for comparison. Throws `PairingInputError`.
    func canonicalPeerID(from text: String) async throws -> String
    /// Call only after the user has compared and approved the complete ID.
    /// Joining leaves the group that this computer was in. The hub may approve several.
    func approve(peerID: String, as role: PairingRole) async throws
    /// On the hub: takes a computer out of the group, or its approval back.
    func remove(peerID: String) async throws
    /// Leaves the group. On the hub, that ends it.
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
