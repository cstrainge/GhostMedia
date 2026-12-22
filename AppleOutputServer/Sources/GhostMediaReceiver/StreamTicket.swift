import Foundation

/// Lets one connection join a stream that was just started: the token works once, for a
/// short time, and only for that stream.
struct StreamTicket {
    static let lifetime = Duration.seconds(5)

    let sessionID: Data
    let streamID: UInt32
    /// A secret. Never log it.
    let token = Data((0..<32).map { _ in UInt8.random(in: .min ... .max) })
    private(set) var isUsed = false
    private let expiry = ContinuousClock.now + lifetime

    init(sessionID: Data, streamID: UInt32) {
        self.sessionID = sessionID
        self.streamID = streamID
    }

    mutating func use(sessionID: Data, streamID: UInt32, token: Data) -> Bool {
        guard !isUsed, expiry > .now, matches(sessionID: sessionID, streamID: streamID),
              Self.isEqual(self.token, token) else { return false }
        isUsed = true
        return true
    }

    func matches(sessionID: Data, streamID: UInt32) -> Bool {
        self.sessionID == sessionID && self.streamID == streamID
    }

    /// Takes the same time wherever the values differ.
    private static func isEqual(_ a: Data, _ b: Data) -> Bool {
        a.count == b.count && zip(a, b).reduce(UInt8(0)) { $0 | ($1.0 ^ $1.1) } == 0
    }
}
