import Foundation
import GhostMediaAppleSecurity

extension ReceiverConfiguration {
    /// The public Phase 3 lab identities, matching the harness and the Windows tools.
    /// Anyone can impersonate either side with them, so callers must require an explicit
    /// `--phase3-test` option and must never fall back to this.
    public static func phase3Test(
        tcpPort: UInt16 = 51_837, udpPort: UInt16 = 51_838
    ) throws -> ReceiverConfiguration {
        let applePrivateKey = Data([
            0xa2, 0x8b, 0x45, 0x19, 0xde, 0x70, 0x36, 0xc4, 0x5f, 0x0d, 0x91, 0x2a, 0x68, 0xb7, 0xe3, 0x54,
            0x9c, 0x21, 0xf6, 0x80, 0x3b, 0xad, 0x47, 0xd2, 0x75, 0x0e, 0x6a, 0x98, 0xc5, 0x14, 0xbf, 0x62,
        ])
        let windowsPrivateKey = Data([
            0x01, 0x72, 0x65, 0x9f, 0x44, 0x3a, 0x8c, 0xd1, 0x20, 0x6e, 0x55, 0x11, 0x93, 0x27, 0xba, 0x6f,
            0x32, 0xe8, 0x09, 0x4c, 0xa1, 0x7d, 0xf0, 0x58, 0x6b, 0xc3, 0x16, 0x84, 0x2d, 0x97, 0x3e, 0xfa,
        ])
        return try ReceiverConfiguration(
            identity: .phase3TestIdentity(
                privateKeyRaw: applePrivateKey,
                serverID: UUID(uuidString: "01234567-89ab-cdef-0123-456789abcdef")!
            ),
            clientSPKIDigest: AppleOutputIdentity
                .phase3TestIdentity(privateKeyRaw: windowsPrivateKey).spkiDigest,
            tcpPort: tcpPort,
            udpPort: udpPort
        )
    }
}
