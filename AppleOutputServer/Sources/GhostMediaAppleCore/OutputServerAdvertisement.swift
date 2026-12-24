@preconcurrency import Foundation
import os

public struct OutputServerAdvertisementConfiguration: Equatable, Sendable {
    public let name: String
    public let port: UInt16

    /// `name` is public, so it must not identify the owner or this Mac.
    public init(name: String = "GhostMedia", port: UInt16) {
        self.name = name
        self.port = port
    }
}

public enum OutputServerAdvertisementState: Equatable, Sendable {
    case stopped
    case publishing
    case published
    case failed(errorCode: Int)
}

/// DNS-SD publication for the authenticated Apple control listener. This
/// adapter only advertises an already-bound listener; ownership of TLS, sockets,
/// and admission policy remains with the output-server service.
@MainActor
public final class OutputServerAdvertisement: NSObject, @preconcurrency NetServiceDelegate {
    public static let serviceType = "_ghostmedia._tcp."
    public static let domain = "local."

    public private(set) var state: OutputServerAdvertisementState = .stopped
    private var service: NetService?
    private let log = Logger(subsystem: "com.ghostmedia.output-server", category: "discovery")

    public override init() {}

    public func start(configuration: OutputServerAdvertisementConfiguration) {
        stop()
        let service = NetService(
            domain: Self.domain,
            type: Self.serviceType,
            name: configuration.name,
            port: Int32(configuration.port)
        )
        service.delegate = self
        service.setTXTRecord(Self.txtRecord)
        self.service = service
        state = .publishing
        service.publish()
    }

    public func stop() {
        service?.stop()
        service = nil
        state = .stopped
    }

    /// Computers that announce another one cannot connect.
    public static let version = 2

    /// What docs/14 section 2 allows. Anything identifying waits for TLS.
    public static var txtRecord: Data {
        NetService.data(fromTXTRecord: ["v": Data(String(version).utf8)])
    }

    public func netServiceDidPublish(_ sender: NetService) {
        guard sender === service else { return }
        state = .published
        log.notice("advertising on port \(sender.port)")
    }

    public func netService(_ sender: NetService, didNotPublish errorDict: [String: NSNumber]) {
        guard sender === service else { return }
        let code = errorDict[NetService.errorCode]?.intValue ?? -1
        state = .failed(errorCode: code)
        log.error("could not advertise, error \(code)")
    }
}
