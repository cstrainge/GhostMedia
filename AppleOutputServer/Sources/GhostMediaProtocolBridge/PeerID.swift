import Foundation

public enum PeerIDError: Error, Equatable, Sendable {
    case wrongLength(Int)
    case invalidCharacter(Character)
    case notCanonical
}

extension ProtocolCore {
    /// Reads a peer ID as a person might paste it: spaces, line breaks and letter case
    /// are ignored. Anything else must be exactly the canonical 52 characters.
    public static func spkiDigest(forPeerID text: String) throws -> Data {
        let characters = text.lowercased().filter { !$0.isWhitespace }
        let alphabet = Array("abcdefghijklmnopqrstuvwxyz234567")
        var digest = Data()
        var bits: UInt32 = 0
        var bitCount = 0
        for character in characters {
            guard let value = alphabet.firstIndex(of: character) else {
                throw PeerIDError.invalidCharacter(character)
            }
            bits = (bits << 5 | UInt32(value)) & 0xfff
            bitCount += 5
            if bitCount >= 8 {
                bitCount -= 8
                digest.append(UInt8(truncatingIfNeeded: bits >> UInt32(bitCount)))
            }
        }
        guard characters.count == 52, digest.count == 32 else {
            throw PeerIDError.wrongLength(characters.count)
        }
        // Rejects nonzero padding bits, so each digest has exactly one spelling.
        guard try peerID(forSPKIDigest: digest) == characters else { throw PeerIDError.notCanonical }
        return digest
    }
}
