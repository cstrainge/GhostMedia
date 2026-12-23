import Foundation
import GhostMediaProtocolBridge

/// What the peer has on its clipboard for this computer.
public struct ClipboardOffer: Equatable, Sendable {
    public let change: UInt32
    public let formats: Set<ClipboardFormat>
}

/// The rules of docs/12 section 8 for one connection. It does no input or output itself.
/// Times are in seconds. After an error, close the connection.
public struct ClipboardLink: Sendable {
    public enum Event: Equatable, Sendable {
        /// The peer's copy replaces what it offered before. Nil: it offers nothing now.
        case offered(ClipboardOffer?)
        /// Answer with `data` or `refuse`.
        case requested(change: UInt32, ClipboardFormat, onlyIfSmall: Bool)
        /// Stop sending, with the last part or a `refuse`.
        case cancelled
        /// A fetch ended. Nil if there is nothing to paste.
        case fetched(ClipboardOffer, ClipboardFormat, Result<Data, ClipboardFetchError>)
    }

    private struct Fetch {
        let offer: ClipboardOffer
        let format: ClipboardFormat
        let limit: Int
        let began: Double
        var lastPart: Double?
        var data = Data()
        /// It was cancelled, and the peer has still to finish it.
        var isAbandoned = false
    }

    static let firstPartTimeout = 5.0, partTimeout = 2.0, fetchTimeout = 10.0

    private let isClient: Bool
    /// The latest offer sent, and the highest one received.
    public private(set) var sent: UInt32 = 0
    private var seen: UInt32 = 0
    private var fetch: Fetch?

    public init(isClient: Bool) { self.isClient = isClient }

    /// Something was copied here. An empty set means nothing to share.
    public mutating func copied(_ formats: Set<ClipboardFormat>) throws -> ClipboardMessage {
        guard sent < .max else { throw InputStreamError.exhausted }
        sent += 1
        return .offer(change: sent, seen: seen, formats)
    }

    public var isFetching: Bool { fetch != nil }

    /// Returns nil while another fetch is open.
    public mutating func fetch(
        _ format: ClipboardFormat, of offer: ClipboardOffer, onlyIfSmall: Bool = false,
        at now: Double
    ) -> ClipboardMessage? {
        guard fetch == nil else { return nil }
        fetch = Fetch(
            offer: offer, format: format,
            limit: onlyIfSmall ? ClipboardLimits.smallTextBytes : ClipboardLimits.maximumBytes(format),
            began: now)
        return .request(change: offer.change, format, onlyIfSmall: onlyIfSmall)
    }

    /// `isAllowed` is this computer's own permission to share its clipboard.
    public mutating func receive(
        _ message: ClipboardMessage, isAllowed: Bool, at now: Double
    ) throws -> Event? {
        switch message {
        case .offer(let change, let theirs, let formats):
            guard change == seen &+ 1, change != 0, theirs <= sent else {
                throw InputStreamError.outOfSequence
            }
            seen = change  // Also counts when the offer is ignored.
            guard isAllowed else { return nil }
            // Both copied at the same moment, and the client's copy wins.
            if theirs < sent, isClient { return nil }
            return .offered(
                formats.isEmpty ? nil : ClipboardOffer(change: change, formats: formats))
        case .request(let change, let format, let onlyIfSmall):
            guard change <= sent else { throw InputStreamError.malformed }
            return .requested(change: change, format, onlyIfSmall: onlyIfSmall)
        case .cancel:
            return .cancelled  // It may cross with the last part, so it may be about nothing.
        case .data(let change, let format, let part, let isLast):
            var current = try open(change, format)
            guard current.data.count + part.count <= current.limit else {
                throw InputStreamError.malformed
            }
            if !current.isAbandoned { current.data += part }
            current.lastPart = now
            fetch = isLast ? nil : current
            guard isLast, !current.isAbandoned else { return nil }
            let isValid = ClipboardLimits.isValid(current.data, format)
            return .fetched(
                current.offer, format, isValid ? .success(current.data) : .failure(.invalid))
        case .refuse(let change, let format, let reason):
            let current = try open(change, format)
            fetch = nil
            return current.isAbandoned
                ? nil : .fetched(current.offer, format, .failure(.refused(reason)))
        }
    }

    /// Call often during a fetch. Returns what to send and what happened if it takes too long.
    public mutating func tick(at now: Double) -> (ClipboardMessage, Event)? {
        guard var current = fetch, !current.isAbandoned else { return nil }
        let isLate = now - current.began > Self.fetchTimeout
            || current.lastPart.map { now - $0 > Self.partTimeout }
                ?? (now - current.began > Self.firstPartTimeout)
        guard isLate else { return nil }
        current.isAbandoned = true
        current.data = Data()
        fetch = current
        return (
            .cancel(change: current.offer.change, current.format),
            .fetched(current.offer, current.format, .failure(.tooSlow))
        )
    }

    private func open(_ change: UInt32, _ format: ClipboardFormat) throws -> Fetch {
        guard let fetch, fetch.offer.change == change, fetch.format == format else {
            throw InputStreamError.malformed
        }
        return fetch
    }
}

public enum ClipboardFetchError: Error, Equatable, Sendable {
    case refused(ClipboardRefusal)
    /// The contents broke the rules.
    case invalid
    case tooSlow
    case disconnected
}
