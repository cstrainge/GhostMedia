import Foundation
import GhostMediaProtocolBridge

/// Seals and opens GMA/1 datagrams: a 64-byte header, ciphertext, and a 16-byte tag.
public enum ProtectedMedia {
    private static let headerLength = 64
    private static let tagLength = 16

    public static func seal(header: MediaHeader, plaintext: Data, key: Data) throws -> Data {
        let aad = try ProtocolCore.buildMediaAAD(header)
        let nonce = try ProtocolCore.buildMediaNonce(
            keyEpoch: header.keyEpoch, sequence: header.sequence
        )
        let sealed = try AppleAESGCM.seal(plaintext, key: key, nonce: nonce, authenticating: aad)
        return aad + sealed.ciphertext + sealed.tag
    }

    /// `header` must have been decoded from `datagram`. Throws if authentication fails.
    public static func open(_ datagram: Data, header: MediaHeader, key: Data) throws -> Data {
        let start = datagram.startIndex
        let payloadStart = start + headerLength
        let payloadEnd = payloadStart + Int(header.payloadLength)
        guard datagram.endIndex == payloadEnd + tagLength else {
            throw ProtocolCoreError.callFailed(
                operation: "ProtectedMedia.open", status: "length mismatch"
            )
        }
        return try AppleAESGCM.open(
            AESGCMSealedPayload(
                ciphertext: datagram.subdata(in: payloadStart..<payloadEnd),
                tag: datagram.subdata(in: payloadEnd..<datagram.endIndex)
            ),
            key: key,
            nonce: ProtocolCore.buildMediaNonce(
                keyEpoch: header.keyEpoch, sequence: header.sequence
            ),
            authenticating: datagram.subdata(in: start..<payloadStart)
        )
    }
}
