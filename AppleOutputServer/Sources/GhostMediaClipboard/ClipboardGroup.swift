import Foundation
import GhostMediaProtocolBridge

/// Which copy is the newest among the computers that share a clipboard, by the rules of
/// docs/14 section 8. It does no input or output itself.
public struct ClipboardGroup: Sendable {
    /// What an `offer` says.
    public struct Offer: Equatable, Sendable {
        /// The sender's own latest copy, or 0.
        public let change: UInt32
        /// The highest number that the sender knows from anyone.
        public let seen: UInt32
        public let formats: Set<ClipboardFormat>

        public init(change: UInt32, seen: UInt32, formats: Set<ClipboardFormat>) {
            (self.change, self.seen, self.formats) = (change, seen, formats)
        }
    }

    private struct Copy: Equatable {
        let number: UInt32
        let owner: Data
        func isNewer(than other: Copy) -> Bool {
            number != other.number
                ? number > other.number : owner.lexicographicallyPrecedes(other.owner)
        }
    }

    /// Decides between copies with the same number. The lower one wins.
    public var ownKey = Data()
    /// This computer's own latest copy, or 0.
    public private(set) var ownNumber: UInt32 = 0
    private var ownFormats: Set<ClipboardFormat> = []
    private var highest: UInt32 = 0
    private var newest: Copy?

    public init() {}

    /// Something was copied here while sharing. An empty set means that it can't be shared, but
    /// it replaces the older copy all the same. Nil when the numbers are used up.
    public mutating func copied(_ formats: Set<ClipboardFormat>) -> Offer? {
        guard highest < .max else { return nil }
        highest += 1
        (ownNumber, ownFormats) = (highest, formats)
        newest = Copy(number: ownNumber, owner: ownKey)
        return report
    }

    /// Returns what to send, or nil if there is nothing here to take back.
    public mutating func stopSharing() -> Offer? {
        guard isOwnNewest, !ownFormats.isEmpty else {
            ownFormats = []
            return nil
        }
        return copied([])
    }

    /// The clipboard no longer has the copy that was offered.
    public mutating func forgetOwn() { ownFormats = [] }

    /// The first message for a new connection.
    public var report: Offer {
        Offer(change: ownNumber, seen: highest, formats: isOwnNewest ? ownFormats : [])
    }

    /// Returns whether that copy is the newest now. It may be one that was known already.
    public mutating func received(_ offer: Offer, from owner: Data) -> Bool {
        highest = max(highest, offer.change, offer.seen)
        guard offer.change > 0, offer.change >= offer.seen, offer.change == highest else {
            return false
        }
        let copy = Copy(number: offer.change, owner: owner)
        if let newest, newest != copy, !copy.isNewer(than: newest) { return false }
        newest = copy
        return true
    }

    public func isNewest(_ number: UInt32, from owner: Data) -> Bool {
        newest == Copy(number: number, owner: owner) && number == highest
    }

    private var isOwnNewest: Bool { ownNumber > 0 && isNewest(ownNumber, from: ownKey) }
}
