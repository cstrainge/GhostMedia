import AppKit
import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaClipboard

private func roundTrip(_ message: ClipboardMessage) throws -> ClipboardMessage {
    let data = try message.encoded()
    let header = try ClipboardHeader(data.prefix(ClipboardLimits.headerBytes))
    return try ClipboardMessage(header, payload: data.dropFirst(ClipboardLimits.headerBytes))
}

@Test func everyMessageSurvivesTheWire() throws {
    for message: ClipboardMessage in [
        .offer(change: 1, seen: 0, []), .offer(change: 2, seen: 9, [.text, .png]),
        .request(change: 2, .text, onlyIfSmall: true), .request(change: 2, .png, onlyIfSmall: false),
        .data(change: 2, .png, Data([1, 2]), isLast: false), .data(change: 2, .text, Data(), isLast: true),
        .refuse(change: 2, .text, .notSmall), .cancel(change: 2, .png),
    ] { #expect(try roundTrip(message) == message) }
}

private let low = Data([1]), middle = Data([2]), high = Data([3])

/// A class, because the test macros can't call what changes a struct.
private final class Computer {
    private var group = ClipboardGroup()
    init(_ key: Data) { group.ownKey = key }
    var report: ClipboardGroup.Offer { group.report }
    func copied(_ formats: Set<ClipboardFormat>) -> ClipboardGroup.Offer? { group.copied(formats) }
    func received(_ offer: ClipboardGroup.Offer, from key: Data) -> Bool {
        group.received(offer, from: key)
    }
    func stopSharing() -> ClipboardGroup.Offer? { group.stopSharing() }
    func isNewest(_ number: UInt32, from key: Data) -> Bool { group.isNewest(number, from: key) }
}

@Test func theNewestCopyIsTheSameOnEveryComputer() throws {
    // All three copy at the same moment, and hear of it in different orders.
    let keys = [low, middle, high]
    let groups = keys.map(Computer.init)
    let offers = groups.indices.map { groups[$0].copied([.text])! }
    for order in [[0, 1, 2], [2, 1, 0], [1, 2, 0]].enumerated() {
        for from in order.element where from != order.offset {
            _ = groups[order.offset].received(offers[from], from: keys[from])
        }
    }
    for (index, group) in groups.enumerated() {
        #expect(group.isNewest(1, from: low), "\(index)")
        #expect(group.report == .init(change: 1, seen: 1, formats: index == 0 ? [.text] : []))
    }
    // The next copy anywhere is newer than all of them.
    let next = try #require(groups[2].copied([.png]))
    #expect(next == .init(change: 2, seen: 2, formats: [.png]))
    #expect(groups[0].received(next, from: high) && groups[1].received(next, from: high))
}

@Test func aComputerThatRestartedLearnsHowFarTheOthersAre() throws {
    let here = Computer(low)
    // Somebody who has left made copy 7, and this one is only told of it.
    #expect(!here.received(.init(change: 3, seen: 7, formats: []), from: high))
    let mine = try #require(here.copied([.text]))
    #expect(mine.change == 8)
    // An older copy brings nothing back, even from a computer that knows no newer one.
    #expect(!here.received(.init(change: 5, seen: 5, formats: [.text]), from: high))
    #expect(here.report == mine)
    // The same copy again, after a new connection, is still the newest.
    let other = ClipboardGroup.Offer(change: 9, seen: 9, formats: [.text])
    #expect(here.received(other, from: high) && here.received(other, from: high))
    #expect(here.report == .init(change: 8, seen: 9, formats: []))
}

@Test func stoppingTakesBackOnlyOnesOwnCopy() throws {
    let here = Computer(low)
    #expect(here.stopSharing() == nil)  // Nothing was offered.
    _ = here.copied([.text])
    #expect(here.stopSharing() == .init(change: 2, seen: 2, formats: []))
    #expect(here.stopSharing() == nil)
    _ = here.copied([.text])
    _ = here.received(.init(change: 4, seen: 4, formats: [.png]), from: high)
    #expect(here.stopSharing() == nil)
    #expect(here.isNewest(4, from: high))
    // A number that is used up stops sharing, and nothing worse.
    _ = here.received(.init(change: 5, seen: .max, formats: []), from: high)
    #expect(here.copied([.text]) == nil)
}

@Test func offersOnAConnectionKeepToTheirOrder() throws {
    func receive(_ messages: [ClipboardMessage]) throws {
        var link = ClipboardLink()
        for message in messages { _ = try link.receive(message, at: 0) }
    }
    try receive([.offer(change: 0, seen: 0, []), .offer(change: 3, seen: 3, [.text]),
                 .offer(change: 3, seen: 9, []), .offer(change: 10, seen: 10, [])])
    for wrong: [ClipboardMessage] in [
        [.request(change: 1, .text, onlyIfSmall: true)],  // Not an offer first.
        [.offer(change: 0, seen: 0, [.text])],
        [.offer(change: 3, seen: 3, [.text]), .offer(change: 2, seen: 3, [.text])],
        [.offer(change: 3, seen: 3, [.text]), .offer(change: 3, seen: 3, [.text])],
        [.offer(change: 0, seen: 0, []), .request(change: 1, .text, onlyIfSmall: true)],
    ] {
        #expect(throws: InputStreamError.self, "\(wrong)") { try receive(wrong) }
    }
}

private func greeted() throws -> ClipboardLink {
    var link = ClipboardLink()
    _ = try link.receive(.offer(change: 0, seen: 0, []), at: 0)
    return link
}

@Test func contentsArriveInPartsAndAreChecked() throws {
    var link = try greeted()
    let offer = ClipboardOffer(change: 1, formats: [.text])
    _ = try link.receive(.offer(change: 1, seen: 0, [.text]), at: 0)
    func get(_ parts: [String]) throws -> ClipboardLink.Event? {
        #expect(link.fetch(.text, of: offer, at: 0) == .request(change: 1, .text, onlyIfSmall: false))
        #expect(link.fetch(.png, of: offer, at: 0) == nil)
        var last: ClipboardLink.Event?
        for (index, part) in parts.enumerated() {
            last = try link.receive(
                .data(change: 1, .text, Data(part.utf8), isLast: index == parts.count - 1),
                at: 0)
        }
        return last
    }
    #expect(try get(["ab", "c\n"]) == .fetched(offer, .text, .success(Data("abc\n".utf8))))
    #expect(try get(["a\r"]) == .fetched(offer, .text, .failure(.invalid)))
    // Nothing was asked for.
    #expect(throws: InputStreamError.self) {
        try link.receive(.data(change: 1, .text, Data([65]), isLast: true), at: 0)
    }
}

@Test func moreThanWasAskedForIsRefused() throws {
    var link = try greeted()
    let offer = ClipboardOffer(change: 1, formats: [.text])
    _ = link.fetch(.text, of: offer, onlyIfSmall: true, at: 0)
    let part = Data(repeating: 65, count: 65_536)
    #expect(try link.receive(.data(change: 1, .text, part, isLast: false), at: 0) == nil)
    #expect(throws: InputStreamError.self) {
        try link.receive(.data(change: 1, .text, Data([65]), isLast: true), at: 0)
    }
}

@Test func aSlowFetchIsCancelledAndItsRestIgnored() throws {
    var link = try greeted()
    let offer = ClipboardOffer(change: 1, formats: [.png])
    _ = link.fetch(.png, of: offer, at: 0)
    #expect(link.tick(at: 4.9) == nil)
    let late = link.tick(at: 5.1)
    let (message, event) = try #require(late)
    #expect(message == .cancel(change: 1, .png))
    #expect(event == .fetched(offer, .png, .failure(.tooSlow)))
    #expect(link.tick(at: 20) == nil)
    #expect(link.fetch(.png, of: offer, at: 20) == nil)  // The peer has still to finish.
    #expect(try link.receive(.data(change: 1, .png, Data([1]), isLast: false), at: 20) == nil)
    #expect(try link.receive(.refuse(change: 1, .png, .changed), at: 20) == nil)
    // Later parts have less time, and everything together 10 seconds.
    _ = link.fetch(.png, of: offer, at: 30)
    for time in [34.0, 35.9, 37.8, 39.7] {
        _ = try link.receive(.data(change: 1, .png, Data([1]), isLast: false), at: time)
        #expect(link.tick(at: time + 0.1) == nil)
    }
    #expect(link.tick(at: 40.1) != nil)
}

@Test func filesAndSecretsAreNeverOffered() {
    func formats(_ types: String...) -> Set<ClipboardFormat> {
        MacPasteboard.formats(of: types.map { .init($0) })
    }
    #expect(formats("public.utf8-plain-text", "public.html") == [.text])
    #expect(formats("public.tiff", "public.utf8-plain-text") == [.text, .png])
    #expect(formats("public.rtf") == [])
    #expect(formats("public.file-url", "public.utf8-plain-text", "public.tiff") == [])
    #expect(formats("public.utf8-plain-text", "org.nspasteboard.ConcealedType") == [])
    #expect(formats("public.utf8-plain-text", "org.nspasteboard.TransientType") == [])
}

@Test func contentsAreMadeReadyToSend() throws {
    let text = Data("a\r\nb\rc\n".utf8)
    #expect(ClipboardContents.convert(text, .text) == .success(Data("a\nb\nc\n".utf8)))
    #expect(ClipboardContents.convert(nil, .text) == .failure(.init(.unavailable)))
    #expect(ClipboardContents.convert(Data([65, 0]), .text) == .failure(.init(.unavailable)))
    let long = Data(repeating: 65, count: 65_537)
    #expect(ClipboardContents.convert(long, .text, onlyIfSmall: true) == .failure(.init(.notSmall)))
    #expect(ClipboardContents.convert(long, .text) == .success(long))
    let huge = Data(repeating: 65, count: 1_048_577)
    #expect(ClipboardContents.convert(huge, .text) == .failure(.init(.tooBig)))
    // An app that copies only TIFF.
    let image = try #require(NSBitmapImageRep(
        bitmapDataPlanes: nil, pixelsWide: 30, pixelsHigh: 20, bitsPerSample: 8, samplesPerPixel: 4,
        hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0))
    let png = try ClipboardContents.convert(image.tiffRepresentation, .png).get()
    #expect(NSBitmapImageRep(data: png)?.pixelsWide == 30)
    #expect(ClipboardContents.convert(Data([1, 2, 3]), .png) == .failure(.init(.unavailable)))
}

/// Uses a private clipboard, never the user's.
@MainActor @Test func aMacClipboardKeepsTextAndPromises() throws {
    let board = NSPasteboard.withUniqueName()
    defer { board.releaseGlobally() }
    let pasteboard = MacPasteboard(board)
    #expect(pasteboard.mayRead)
    let change = pasteboard.write(text: Data("hi\n".utf8), promised: [.png]) { _ in Data([1, 2]) }
    #expect(board.string(forType: .string) == "hi\n")
    #expect(pasteboard.formats() == [.text, .png])
    #expect(board.data(forType: .png) == Data([1, 2]))
    #expect(pasteboard.changeCount == change)  // Delivering it is not a copy.
    pasteboard.clear(ifUnchangedSince: change - 1)
    #expect(pasteboard.read(.text) == Data("hi\n".utf8))
    pasteboard.clear(ifUnchangedSince: change)
    #expect(pasteboard.formats().isEmpty)
}
