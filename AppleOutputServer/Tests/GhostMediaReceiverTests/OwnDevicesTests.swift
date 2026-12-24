import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

/// Lists until the camera is known, as a session does every second.
private func settled(_ devices: OwnDevices, camera: MemberDevice.State) -> [MemberDevice] {
    let deadline = Date(timeIntervalSinceNow: 5)
    while devices.list()[2].state != camera, Date() < deadline { Thread.sleep(forTimeInterval: 0.01) }
    return devices.list()
}

@Test func theDevicesOfThisMacKeepTheirNumbers() throws {
    let name = "GhostMedia test \(UUID().uuidString)"
    let defaults = try #require(UserDefaults(suiteName: name))
    defer { defaults.removePersistentDomain(forName: name) }
    let first = settled(OwnDevices(defaults: defaults) { $0 == .sound ? .ready : .notPermitted }, camera: .notPermitted)
    #expect(first.map(\.kind) == [.sound, .microphone, .camera, .sound])
    #expect(first.map(\.part) == [.uses, .provides, .provides, .provides])
    #expect(first.map(\.state) == [.ready, .notPermitted, .notPermitted, .ready])
    #expect(first[3].label.hasSuffix("(stand-in)"))
    #expect(Set(first.map(\.id)).count == 4 && !first.contains { $0.id == 0 })
    // After a restart, with a permission more.
    let second = settled(OwnDevices(defaults: defaults) { _ in .ready }, camera: .ready)
    #expect(second.map(\.id) == first.map(\.id) && second.allSatisfy { $0.state == .ready })
    // Something else in one place gives only that device a new number.
    defaults.set("nonsense", forKey: "device.camera")
    let third = OwnDevices(defaults: defaults) { _ in .missing }.list()
    #expect(third[0].id == first[0].id && third[1].id == first[1].id && third[2].id != first[2].id)
}

@Test func aCameraThatMacOSNeverFindsHoldsUpNothing() throws {
    let name = "GhostMedia test \(UUID().uuidString)"
    let defaults = try #require(UserDefaults(suiteName: name))
    defer { defaults.removePersistentDomain(forName: name) }
    let stuck = DispatchSemaphore(value: 0)
    let devices = OwnDevices(defaults: defaults) {
        if $0 == .camera { stuck.wait() }
        return .ready
    }
    let began = ContinuousClock.now
    for _ in 0..<100 { #expect(devices.list().map(\.state) == [.ready, .ready, .missing, .ready]) }
    #expect(ContinuousClock.now - began < .seconds(1))
    stuck.signal()
    for _ in 0..<100 { stuck.signal() }
    #expect(settled(devices, camera: .ready)[2].state == .ready)
}
