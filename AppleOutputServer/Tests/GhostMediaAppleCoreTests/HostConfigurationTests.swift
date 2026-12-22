import GhostMediaAppleCore
import Foundation
import Testing

@Test
func everyAppleHostUsesTheOutputServerProtocolRoleByDefault() {
    let macOS = HostConfiguration(displayName: "Mac", platform: .macOS)
    let iOS = HostConfiguration(displayName: "iPhone", platform: .iOS)

    #expect(macOS.protocolRole == .appleOutputServer)
    #expect(iOS.protocolRole == .appleOutputServer)
}

@Test
@MainActor
func outputServerAdvertisementUsesTheV1DNSServiceAndTXTFields() {
    let record = NetService.dictionary(fromTXTRecord: OutputServerAdvertisement.txtRecord)
    #expect(record == ["v": Data("1".utf8), "caps": Data("audio-out".utf8)])
    #expect(OutputServerAdvertisementConfiguration(port: 51_837).name == "GhostMedia")
    #expect(OutputServerAdvertisement.serviceType == "_ghostmedia._tcp.")
}

@Test
func statusTextFollowsTheUXContract() {
    func text(_ state: OutputServerState, paused: Bool = false) -> String {
        OutputServerSnapshot(state: state, isPaused: paused).statusText
    }
    #expect(text(.listening(connectionLost: false)) == "Ready to receive")
    #expect(text(.listening(connectionLost: true)) == "Connection lost")
    #expect(text(.connected(clientLabel: "Windows PC")) == "Connected to Windows PC")
    #expect(text(.streaming(clientLabel: "Windows PC")) == "Streaming from Windows PC")
    #expect(text(.streaming(clientLabel: "Windows PC"), paused: true) == "Audio paused")
}
