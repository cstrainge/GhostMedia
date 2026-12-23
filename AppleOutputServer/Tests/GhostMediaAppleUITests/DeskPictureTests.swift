import CoreGraphics
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaAppleUI

private let size = CGSize(width: 640, height: 380)
private let mac = [
    DeskMonitor(
        id: 1, isMain: true, x: 0, y: 0, width: 1204, height: 753, pixelWidth: 2408,
        pixelHeight: 1506)
]
private let pc = [
    DeskMonitor(
        id: 1, isMain: true, x: 0, y: 0, width: 3840, height: 2160, pixelWidth: 3840,
        pixelHeight: 2160)
]
private func picture(_ place: DeskPlace? = nil) throws -> DeskPicture {
    let place = try place ?? Desk.defaultPlace(own: mac, other: pc, ownIsClient: false)
    return try #require(DeskPicture(desk: Desk(own: mac, other: pc, place: place), size: size))
}

@Test func theClientFitsOnEverySideAtTheSameScale() throws {
    let start = try picture()
    for edge in InputEdge.allCases {
        let desk = try #require(start.afterDrop(start.dropPoint(toward: edge)))
        #expect(desk.place.edge == edge)
        let moved = try picture(desk.place)
        #expect(moved.scale == start.scale && moved.own == start.own)
        let room = CGRect(origin: .zero, size: size).insetBy(dx: -0.5, dy: -0.5)
        #expect(room.contains(moved.client[0].frame))
        #expect(!moved.client[0].frame.insetBy(dx: 0.5, dy: 0.5).intersects(moved.own[0].frame))
        // One on each computer, where they touch.
        #expect(moved.crossings.count == 2)
    }
}

@Test func dragsCountInPointsOfThePicture() throws {
    let start = try picture()
    let frame = start.client[0].frame
    // To the right of this Mac.
    let drag = CGSize(width: start.own[0].frame.maxX - frame.minX + 3, height: 0)
    let desk = try #require(start.afterDrop(start.dropPoint(after: drag)))
    #expect(desk.place.edge == .right)
    // Hardly moved, it stays.
    let same = try #require(start.afterDrop(start.dropPoint(after: CGSize(width: 2, height: 1))))
    #expect(same.place.edge == .left && same.place.offset == start.desk.place.offset)
    // Far outside the window is still a side.
    let far = start.dropPoint(after: CGSize(width: 1e9, height: 0))
    #expect(start.afterDrop(far)?.place.edge == .right)
}
