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
func outputServerAdvertisementSaysOnlyWhichVersionItIs() {
    let record = NetService.dictionary(fromTXTRecord: OutputServerAdvertisement.txtRecord)
    #expect(record == ["v": Data("2".utf8)])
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
    #expect(text(.streaming(clientLabel: "Windows PC"), paused: true) == "Sound paused")
}
