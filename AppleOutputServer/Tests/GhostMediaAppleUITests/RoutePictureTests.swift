import CoreGraphics
import Foundation
import Testing

@testable import GhostMediaAppleUI
@testable import GhostMediaProtocolBridge

/// Computer 0 is this one and computer 1 the hub. Each sends sound 10 * n + 1 and has speakers
/// 10 * n + 2.
private func picture(
    computers: Int = 2, away: Set<Int> = [], own ownState: MemberDevice.State = .ready, routes: [GroupRoute]
) throws -> RoutePicture {
    let group = try GroupConfiguration(
        groupID: Data(repeating: 7, count: 16), term: 1, revision: 1,
        members: (0..<computers).map {
            GroupMember(publicKey: Data(repeating: UInt8($0 + 1), count: 32), role: $0 == 1 ? .hub : .member, label: "C\($0)")
        }, routes: routes)
    let known = (0..<computers).map { number in
        let first = UInt64(number * 10 + 1)
        return RouteRules.Known(isReached: !away.contains(number), list: MemberDeviceList(
            name: "C\(number)",
            devices: [
                MemberDevice(id: first, kind: .sound, part: .provides, state: .ready, label: "Sound"),
                MemberDevice(id: first + 1, kind: .sound, part: .uses, state: number == 0 ? ownState : .ready, label: "Speakers"),
            ], input: .ready, clipboard: .ready))
    }
    return RoutePicture(RoutingStatus(rules: RouteRules(group: group, known: known), own: 0))
}

private func clipboard(_ member: UInt32) -> GroupRoute {
    GroupRoute(kind: .clipboard, from: member, to: GroupRoute.nobody)
}

@Test func eachConnectionIsOneLineInWords() throws {
    let sound = GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 11, toDevice: 2)
    let input = GroupRoute(kind: .input, from: 1, to: 0)
    let routes = [sound, input, clipboard(0), clipboard(1)]
    #expect(Set(try picture(routes: routes).lines.map(\.text)) == [
        "Sound: C1, Sound, to C0, Speakers (ready)", "Mouse and keyboard: C1 controls C0 (ready)",
        "Clipboard: C0 and C1 (ready)",
    ])
    let stopped = try picture(own: .stopped, routes: [sound])
    #expect(stopped.lines.map(\.text) == ["Sound: C1, Sound, to C0, Speakers (stopped on C0)"])
    let away = try picture(away: [1], routes: [sound])
    #expect(away.lines.map(\.condition) == [.away] && away.title(1) == "C1  •  hub  •  away")
    // A device that is gone still shows where its line ends.
    let gone = try picture(routes: [GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 99, toDevice: 2)])
    #expect(gone.lines[0].condition == .missing && gone.ports.contains { $0.port.device == 99 })
}

@Test func aSharedClipboardIsDrawnFromThisComputerOrOneThatIsThere() throws {
    let all = try picture(computers: 3, routes: (0..<3).map { clipboard($0) })
    #expect(all.lines.map(\.from.member) == [0, 0] && all.lines.allSatisfy { $0.routes.count == 1 })
    let others = try picture(computers: 4, away: [1], routes: (1..<4).map { clipboard($0) })
    #expect(others.lines.map(\.from.member) == [2, 2])
    // Without the last line, nobody is left who shares.
    #expect(try picture(routes: [clipboard(0), clipboard(1)]).lines.map(\.routes.count) == [2])
    #expect(try picture(routes: [clipboard(0)]).lines.isEmpty)
}

@Test func tenComputersFitWithoutOverlapAndLinesCanBePointedAt() throws {
    let routes = (1..<10).map { GroupRoute(kind: .input, from: 0, to: UInt32($0)) }
    let picture = try picture(computers: 10, routes: routes)
    for width in [CGFloat(536), 736, 1_400] {
        let layout = picture.layout(width: width)
        let areas = Array(layout.areas.values)
        #expect(areas.count == picture.ports.count && layout.cards.first?.member == 0)
        #expect(areas.allSatisfy { $0.minX >= 0 && $0.maxX <= width && $0.maxY <= layout.height })
        for (index, area) in areas.enumerated() {
            #expect(!areas.dropFirst(index + 1).contains { $0.intersects(area) })
        }
        for index in picture.lines.indices {
            // Near its arrow it is the only one.
            let end = picture.curve(picture.lines[index], in: layout)[3]
            #expect(picture.line(at: CGPoint(x: end.x - 3, y: end.y), in: layout) == index)
        }
        #expect(picture.line(at: CGPoint(x: 20, y: 20), in: layout) == nil)
    }
}

@Test func aLineIsMadeOrMovedByEitherEnd() throws {
    let sound = GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: 11, toDevice: 2)
    let picture = try picture(computers: 3, routes: [sound])
    let layout = picture.layout(width: 760)
    func port(_ member: UInt32, _ part: MemberDevice.Part, _ device: UInt64) -> RouteRules.Port {
        .init(member: member, kind: .sound, part: part, device: device)
    }
    let start = picture.end(of: port(1, .provides, 11), in: layout), end = picture.end(of: port(0, .uses, 2), in: layout)
    // Not chosen, so a new line begins.
    let new = try #require(picture.held(at: start, selected: nil, in: layout))
    #expect(new == .init(fixed: port(1, .provides, 11), line: nil))
    let third = GroupRoute(kind: .sound, from: 1, to: 2, fromDevice: 11, toDevice: 22)
    let made = picture.dropping(new, on: port(2, .uses, 22))
    #expect(made.joining == .fits(adding: [third], replacing: nil) && made.removing.isEmpty)
    #expect(picture.dropping(new, on: port(0, .uses, 2)).joining == .exists)
    #expect(picture.dropping(new, on: port(0, .provides, 1)).joining == .sameSide)
    // Chosen: the end that is touched moves, and the other stays.
    let moved = try #require(picture.held(at: end, selected: 0, in: layout))
    #expect(moved == .init(fixed: port(1, .provides, 11), line: 0))
    let result = picture.dropping(moved, on: port(2, .uses, 22))
    #expect(result.joining == .fits(adding: [third], replacing: nil) && result.removing == [sound])
    #expect(picture.held(at: CGPoint(x: 2, y: 2), selected: 0, in: layout) == nil)
}
