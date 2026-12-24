import Foundation
import Testing

@testable import GhostMediaAppleCore

private func ip(_ a: UInt32, _ b: UInt32, _ c: UInt32, _ d: UInt32) -> UInt32 {
    a << 24 | b << 16 | c << 8 | d
}

private let home = LocalNetwork(address: ip(192, 168, 8, 20), mask: ip(255, 255, 255, 0))

private func address(_ host: UInt32) -> Data {
    var value = sockaddr_in()
    value.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    value.sin_family = sa_family_t(AF_INET)
    value.sin_addr.s_addr = host.bigEndian
    return withUnsafeBytes(of: value) { Data($0) }
}

@Test func onlyAddressesOnOurOwnNetworksAreTried() {
    #expect(LocalNetwork.isReachable(ip(192, 168, 8, 172), on: [home]))
    for host in [
        ip(192, 168, 8, 0), ip(192, 168, 8, 255),  // The network itself, and broadcast.
        ip(192, 168, 9, 1), ip(10, 0, 0, 1),  // Behind a router.
        ip(127, 0, 0, 1), ip(0, 0, 0, 0), ip(224, 0, 0, 251), ip(255, 255, 255, 255),
        ip(8, 8, 8, 8),
    ] { #expect(!LocalNetwork.isReachable(host, on: [home])) }
    #expect(!LocalNetwork.isReachable(ip(192, 168, 8, 172), on: []))
    // A public address is refused even when it is on an attached network.
    let open = LocalNetwork(address: ip(8, 8, 8, 1), mask: ip(255, 255, 255, 0))
    #expect(!LocalNetwork.isReachable(ip(8, 8, 8, 8), on: [open]))
}

@MainActor @Test func anAnnouncementGivesOnlyUsableAddresses() throws {
    var six = sockaddr_in6()
    six.sin6_len = UInt8(MemoryLayout<sockaddr_in6>.size)
    six.sin6_family = sa_family_t(AF_INET6)
    let near = address(ip(192, 168, 8, 172))
    let found = try #require(ComputerBrowser.computer(
        name: "GhostMedia", port: 51_837,
        addresses: [
            withUnsafeBytes(of: six) { Data($0) }, address(ip(8, 8, 8, 8)), near, near,
            Data([1, 2, 3]),
        ],
        txtRecord: OutputServerAdvertisement.txtRecord, networks: [home]
    ))
    #expect(found == FoundComputer(
        name: "GhostMedia", hosts: ["192.168.8.172"], port: 51_837, version: 2))

    func read(port: Int = 1, _ addresses: [Data], txt: Data? = nil) -> FoundComputer? {
        ComputerBrowser.computer(
            name: "x", port: port, addresses: addresses, txtRecord: txt, networks: [home])
    }
    #expect(read([address(ip(8, 8, 8, 8))]) == nil)
    #expect(read(port: -1, [near]) == nil)
    #expect(read(port: 0, [near]) == nil)
    #expect(read(port: 65_536, [near]) == nil)
    // A record that makes no sense gives no version, and does no harm.
    #expect(read([near])?.version == nil)
    #expect(read([near], txt: Data([255, 1]))?.version == nil)
}
