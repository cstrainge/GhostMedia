import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaInput

private func monitor(
    _ id: UInt32, main: Bool = true, x: Int32 = 0, _ width: UInt32, _ height: UInt32,
    scale: UInt32 = 1
) -> DeskMonitor {
    DeskMonitor(
        id: id, isMain: main, x: x, y: 0, width: width, height: height,
        pixelWidth: width * scale, pixelHeight: height * scale)
}
private let pc = [monitor(1, 3840, 2160)]
private let mac = [monitor(1, 1204, 753, scale: 2), monitor(2, main: false, x: 1204, 1920, 1080)]

/// A PC and a Mac joined by the real message bytes.
private struct Pair {
    var client: DeskLink, server: DeskLink
    private var toServer = [Data](), toClient = [Data]()
    private var clientCodec = InputMessageCodec(), serverCodec = InputMessageCodec()

    init(client saved: DeskPlace? = nil, server other: DeskPlace? = nil) throws {
        client = DeskLink(own: pc, saved: saved, isClient: true)
        server = DeskLink(own: mac, saved: other, isClient: false)
        try fromClient(client.begin(isClient: true))
        try fromServer(server.begin(isClient: false))
    }
    mutating func fromClient(_ events: [DeskEvent]) throws {
        for event in events { toServer.append(try clientCodec.encode(event)) }
    }
    mutating func fromServer(_ events: [DeskEvent]) throws {
        for event in events { toClient.append(try serverCodec.encode(event)) }
    }
    mutating func settle() throws {
        while !toServer.isEmpty || !toClient.isEmpty {
            let (a, b) = (toServer, toClient)
            (toServer, toClient) = ([], [])
            for data in a {
                #expect(InputMessageCodec.isDeskMessage(data))
                try fromServer(server.receive(serverCodec.decodeDesk(data)))
            }
            for data in b { try fromClient(client.receive(clientCodec.decodeDesk(data))) }
        }
    }
    func expectSameDesk() throws {
        #expect(client.other == mac && server.other == pc)
        let ours = try #require(client.desk), theirs = try #require(server.desk)
        #expect(try ours.place.flipped() == theirs.place)
        // Each was told the ways out of its own monitors, so control can always go home.
        #expect(try !client.exits.isEmpty && client.exits == ours.exits())
        #expect(try !server.exits.isEmpty && server.exits == theirs.exits())
    }
}

@Test func bothSidesStartWithTheMacOnTheRight() throws {
    var pair = try Pair()
    #expect(pair.client.desk == nil)
    try pair.settle()
    try pair.expectSameDesk()
    #expect(pair.server.saved == nil)
    let desk = try #require(pair.server.desk)
    #expect(desk.place.edge == .left)
    #expect(try desk.exits().map(\.edge) == [.left])
    let layout = try desk.layout()
    #expect(layout.own.count == 2 && layout.other.count == 1)
    #expect(layout.other[0].x + Int32(layout.other[0].width) == layout.own[0].x)
}

@Test func aDragOnEitherSideShowsOnBoth() throws {
    var pair = try Pair()
    try pair.settle()
    // The PC above the Mac.
    try pair.fromServer(pair.server.drop(x: 0, y: -4000))
    try pair.settle()
    try pair.expectSameDesk()
    #expect(pair.server.saved?.edge == .top && pair.server.saved?.revision == 1)
    #expect(pair.client.saved?.edge == .bottom)
    // Then the Mac to the left of the PC, from the PC.
    try pair.fromClient(pair.client.drop(x: -9000, y: 0))
    try pair.settle()
    try pair.expectSameDesk()
    #expect(pair.client.saved?.edge == .left && pair.client.saved?.revision == 2)
}

@Test func dragsThatCrossOnTheWayEndTheSame() throws {
    var pair = try Pair()
    try pair.settle()
    try pair.fromServer(pair.server.drop(x: 0, y: -4000))
    try pair.fromClient(pair.client.drop(x: -9000, y: 0))
    try pair.settle()
    try pair.expectSameDesk()
    #expect(pair.client.saved?.edge == .left)  // The client's wins a tie.
}

@Test func theNewerSavedPlaceCountsAfterReconnecting() throws {
    let old = DeskPlace(revision: 3, edge: .right, monitor: 1, otherMonitor: 1, offset: 0)
    let new = DeskPlace(revision: 4, edge: .bottom, monitor: 1, otherMonitor: 1, offset: 10)
    for (client, server) in [(old, new), (new, old)] {
        var pair = try Pair(client: client, server: server)
        try pair.settle()
        try pair.expectSameDesk()
        #expect(pair.client.saved?.revision == 4 && pair.server.saved?.revision == 4)
    }
}

@Test func anUnpluggedMonitorDoesNotLoseTheArrangement() throws {
    // The PC stands at the right of the Mac's second monitor.
    let place = DeskPlace(revision: 1, edge: .right, monitor: 2, otherMonitor: 1, offset: 0)
    var pair = try Pair(server: place)
    try pair.settle()
    try pair.fromServer(pair.server.monitorsChanged(to: [mac[0]]))
    try pair.settle()
    #expect(pair.server.saved == place)
    #expect(try #require(pair.server.desk).exits().map(\.monitor) == [1])
    #expect(try !#require(pair.client.desk).exits().isEmpty)
    try pair.fromServer(pair.server.monitorsChanged(to: mac))
    try pair.settle()
    try pair.expectSameDesk()
    #expect(try #require(pair.server.desk).exits().map(\.monitor) == [2])
}

@Test func exitsReplaceTheLastListOnlyWhenComplete() throws {
    var link = DeskLink(own: mac, saved: nil, isClient: false)
    let first = DeskEdgePart(monitor: 1, edge: .left, range: 0...100)
    let second = DeskEdgePart(monitor: 1, edge: .top, range: 5...65535)
    _ = try link.receive(.exit(first, number: 1, count: 1))
    #expect(link.exits == [first])
    _ = try link.receive(.exit(second, number: 1, count: 2))
    #expect(link.exits == [first])
    _ = try link.receive(.exit(first, number: 2, count: 2))
    #expect(link.exits == [second, first])
    _ = try link.receive(.exit(nil, number: 0, count: 0))
    #expect(link.exits.isEmpty)
}

@Test func aListOutOfOrderIsRefused() throws {
    var link = DeskLink(own: mac, saved: nil, isClient: false)
    #expect(throws: InputStreamError.self) {
        try link.receive(.monitor(pc[0], number: 2, count: 2))
    }
    // Two monitors with the same number.
    _ = try link.receive(.monitor(pc[0], number: 1, count: 2))
    #expect(throws: InputStreamError.self) {
        try link.receive(.monitor(pc[0], number: 2, count: 2))
    }
    #expect(link.other.isEmpty)
}
