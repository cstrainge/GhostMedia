import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaReceiver

@Test func theDevicesOfThisMacKeepTheirNumbers() throws {
    let name = "GhostMedia test \(UUID().uuidString)"
    let defaults = try #require(UserDefaults(suiteName: name))
    defer { defaults.removePersistentDomain(forName: name) }
    let first = OwnDevices(defaults: defaults) { $0 == .sound ? .ready : .notPermitted }.list()
    #expect(first.map(\.kind) == [.sound, .microphone, .camera])
    #expect(first.map(\.part) == [.uses, .provides, .provides])
    #expect(first.map(\.state) == [.ready, .notPermitted, .notPermitted])
    #expect(Set(first.map(\.id)).count == 3 && !first.contains { $0.id == 0 })
    // After a restart, with a permission more.
    let second = OwnDevices(defaults: defaults) { _ in .ready }.list()
    #expect(second.map(\.id) == first.map(\.id) && second.allSatisfy { $0.state == .ready })
    // Something else in one place gives only that device a new number.
    defaults.set("nonsense", forKey: "device.camera")
    let third = OwnDevices(defaults: defaults) { _ in .missing }.list()
    #expect(third[0].id == first[0].id && third[1].id == first[1].id && third[2].id != first[2].id)
    // What macOS says is one of the three states, without a question to the user.
    #expect(OwnDevices(defaults: defaults).list().count == 3)
}
