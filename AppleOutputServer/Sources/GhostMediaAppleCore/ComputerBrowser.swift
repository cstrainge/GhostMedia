@preconcurrency import Foundation
import os

/// A computer that announces GhostMedia here. Anyone can announce anything, so this only
/// says where to try a connection. TLS decides who is there.
public struct FoundComputer: Equatable, Sendable {
    public let name: String
    /// IPv4, and on a network that this Mac is attached to.
    public let hosts: [String]
    public let port: UInt16
    /// The version it announces, or nil if that is missing or makes no sense.
    public let version: Int?
}

/// Looks for computers that announce GhostMedia on the local network.
@MainActor
public final class ComputerBrowser: NSObject, @preconcurrency NetServiceBrowserDelegate,
    @preconcurrency NetServiceDelegate {
    /// More than this many announcements are ignored, because anyone can send them.
    static let maximumServices = 64

    /// Runs after each change, with everything that can be reached now.
    public var onChange: ([FoundComputer]) -> Void = { _ in }
    public private(set) var found: [FoundComputer] = []

    private let browser = NetServiceBrowser()
    private let networks: () -> [LocalNetwork]
    private var services: [NetService] = []
    private var isBrowsing = false
    private let log = Logger(subsystem: "com.ghostmedia.output-server", category: "discovery")

    public init(networks: @escaping () -> [LocalNetwork] = LocalNetwork.current) {
        self.networks = networks
        super.init()
        browser.delegate = self
    }

    public func start() {
        guard !isBrowsing else { return }
        isBrowsing = true
        browser.searchForServices(
            ofType: OutputServerAdvertisement.serviceType, inDomain: OutputServerAdvertisement.domain
        )
    }

    public func stop() {
        guard isBrowsing else { return }
        isBrowsing = false
        browser.stop()
        services.forEach(forget)
        services = []
        update()
    }

    /// Asks again for every address, for example after this Mac changed networks.
    public func refresh() {
        for service in services {
            service.stop()
            service.resolve(withTimeout: 5)
        }
        update()
    }

    /// Reads one announcement. Nil if it leads nowhere on these networks.
    static func computer(
        name: String, port: Int, addresses: [Data], txtRecord: Data?, networks: [LocalNetwork]
    ) -> FoundComputer? {
        guard let port = UInt16(exactly: port), port != 0 else { return nil }
        var hosts: [String] = []
        for address in addresses where address.count >= MemoryLayout<sockaddr_in>.size {
            let host = address.withUnsafeBytes { bytes in
                // Copied, because the bytes may not be aligned.
                var copy = sockaddr_in()
                withUnsafeMutableBytes(of: &copy) { $0.copyMemory(from: .init(rebasing: bytes[..<$0.count])) }
                return withUnsafePointer(to: &copy) {
                    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { LocalNetwork.ipv4($0) }
                }
            }
            guard let host, LocalNetwork.isReachable(host, on: networks) else { continue }
            let text = LocalNetwork.text(host)
            if !hosts.contains(text) { hosts.append(text) }
        }
        guard !hosts.isEmpty else { return nil }
        let version = txtRecord.flatMap { NetService.dictionary(fromTXTRecord: $0)["v"] }
            .flatMap { Int(String(decoding: $0, as: UTF8.self)) }
        return FoundComputer(name: name, hosts: hosts, port: port, version: version)
    }

    private func update() {
        let networks = networks()
        let now = services.compactMap {
            Self.computer(
                name: $0.name, port: $0.port, addresses: $0.addresses ?? [],
                txtRecord: $0.txtRecordData(), networks: networks
            )
        }.sorted { $0.name < $1.name }
        guard now != found else { return }
        found = now
        onChange(now)
    }

    private func forget(_ service: NetService) {
        service.stop()
        service.delegate = nil
    }

    // MARK: - NetServiceBrowserDelegate

    public func netServiceBrowser(
        _ browser: NetServiceBrowser, didFind service: NetService, moreComing: Bool
    ) {
        guard isBrowsing, services.count < Self.maximumServices, !services.contains(service)
        else { return }
        services.append(service)
        service.delegate = self
        service.resolve(withTimeout: 5)
    }

    public func netServiceBrowser(
        _ browser: NetServiceBrowser, didRemove service: NetService, moreComing: Bool
    ) {
        services.filter { $0 == service }.forEach(forget)
        services.removeAll { $0 == service }
        update()
    }

    public func netServiceBrowser(
        _ browser: NetServiceBrowser, didNotSearch errorDict: [String: NSNumber]
    ) {
        isBrowsing = false  // So that a later start tries again.
        log.error("could not browse, error \(errorDict[NetService.errorCode]?.intValue ?? -1)")
    }

    // MARK: - NetServiceDelegate

    public func netServiceDidResolveAddress(_ sender: NetService) { update() }

    public func netService(_ sender: NetService, didNotResolve errorDict: [String: NSNumber]) {
        log.notice("a found computer has no address, error \(errorDict[NetService.errorCode]?.intValue ?? -1)")
    }
}
