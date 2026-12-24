import Foundation

/// One IPv4 network that this Mac is attached to.
public struct LocalNetwork: Equatable, Sendable {
    public let address, mask: UInt32

    public init(address: UInt32, mask: UInt32) { (self.address, self.mask) = (address, mask) }

    /// The networks of interfaces that can broadcast, so no loopback, VPN or tunnel.
    public static func current() -> [LocalNetwork] {
        var first: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&first) == 0 else { return [] }
        defer { freeifaddrs(first) }
        return sequence(first: first, next: { $0?.pointee.ifa_next }).compactMap { entry in
            guard let entry = entry?.pointee else { return nil }
            let flags = Int32(bitPattern: entry.ifa_flags)
            guard flags & IFF_UP != 0, flags & IFF_BROADCAST != 0,
                  flags & (IFF_LOOPBACK | IFF_POINTOPOINT) == 0,
                  let address = ipv4(entry.ifa_addr), let mask = ipv4(entry.ifa_netmask)
            else { return nil }
            return LocalNetwork(address: address, mask: mask)
        }
    }

    /// Whether a computer may have this address here. Announcements are not authenticated,
    /// so one must not be able to send a connection to a router's far side or the internet.
    func contains(_ host: UInt32) -> Bool {
        host & mask == address & mask && host != address & mask && host != address | ~mask
    }

    /// Only private and link-local addresses, on a network that this Mac is attached to.
    public static func isReachable(_ host: UInt32, on networks: [LocalNetwork]) -> Bool {
        let isPrivate = host >> 24 == 10 || host >> 20 == 0xAC1 || host >> 16 == 0xC0A8
            || host >> 16 == 0xA9FE
        return isPrivate && networks.contains { $0.contains(host) }
    }

    /// In host byte order, or nil if it is not IPv4.
    static func ipv4(_ address: UnsafePointer<sockaddr>?) -> UInt32? {
        guard let address, address.pointee.sa_family == sa_family_t(AF_INET) else { return nil }
        return address.withMemoryRebound(to: sockaddr_in.self, capacity: 1) {
            UInt32(bigEndian: $0.pointee.sin_addr.s_addr)
        }
    }

    public static func text(_ host: UInt32) -> String {
        [24, 16, 8, 0].map { String(host >> $0 & 0xFF) }.joined(separator: ".")
    }
}
