import Foundation
import Testing

@testable import GhostMediaProtocolBridge

/// "Mac" sends sound 1 and has speakers 2, and "PC" the same with 3 and 4.
private func rules(_ routes: [GroupRoute] = []) throws -> RouteRules {
    let group = try GroupConfiguration(
        groupID: Data(repeating: 7, count: 16), term: 1, revision: 1,
        members: [
            GroupMember(publicKey: Data(repeating: 1, count: 32), role: .hub, label: "Mac"),
            GroupMember(publicKey: Data(repeating: 2, count: 32), label: "PC"),
        ], routes: routes)
    func list(_ name: String, _ first: UInt64) -> MemberDeviceList {
        MemberDeviceList(
            name: name,
            devices: [
                MemberDevice(id: first, kind: .sound, part: .provides, state: .ready, label: "Sound"),
                MemberDevice(id: first + 1, kind: .sound, part: .uses, state: .ready, label: "Speakers"),
            ], input: .ready, clipboard: .ready)
    }
    return RouteRules(group: group, known: [
        .init(isReached: true, list: list("Mac", 1)), .init(isReached: true, list: list("PC", 3)),
    ])
}

private func sound(_ member: UInt32, _ part: MemberDevice.Part, _ device: UInt64) -> RouteRules.Port {
    .init(member: member, kind: .sound, part: part, device: device)
}

@Test func joiningTwoPortsSaysWhatItWouldChange() throws {
    let route = GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 3, toDevice: 2)
    let empty = try rules()
    #expect(empty.joining(sound(1, .provides, 3), sound(0, .uses, 2)) == .fits(adding: [route], replacing: nil))
    #expect(empty.joining(sound(0, .uses, 2), sound(1, .provides, 3)) == .fits(adding: [route], replacing: nil))
    #expect(empty.joining(sound(0, .provides, 1), sound(1, .provides, 3)) == .sameSide)
    #expect(empty.joining(sound(0, .provides, 1), sound(0, .uses, 2)) == .sameComputer)
    #expect(empty.joining(sound(0, .provides, 1), .init(member: 1, kind: .input, part: .uses)) == .otherKind)
    #expect(empty.joining(sound(0, .provides, 99), sound(1, .uses, 4)) == .notThere)
    #expect(try rules([route]).joining(sound(1, .provides, 3), sound(0, .uses, 2)) == .exists)
    let clipboards = empty.joining(
        .init(member: 0, kind: .clipboard, part: nil), .init(member: 1, kind: .clipboard, part: nil))
    guard case .fits(let adding, nil) = clipboards else { Issue.record("\(clipboards)"); return }
    #expect(adding.count == 2 && adding.allSatisfy { $0.kind == .clipboard && $0.to == GroupRoute.nobody })
}

@Test func aRouteSaysWhatIsInItsWayAndWhere() throws {
    let route = GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 3, toDevice: 2)
    var rules = try rules([route])
    func isNow(_ condition: RouteRules.Condition, _ member: UInt32?) throws -> Bool {
        let now = try rules.condition(of: route)
        return now.condition == condition && now.member == member
    }
    #expect(try isNow(.ready, nil))
    rules.known[0].list!.devices[1].state = .stopped
    #expect(try isNow(.stopped, 0))
    rules.known[1].list = nil
    #expect(try isNow(.unknown, 1))
    rules.known[1].isReached = false
    #expect(try isNow(.away, 1))
}
