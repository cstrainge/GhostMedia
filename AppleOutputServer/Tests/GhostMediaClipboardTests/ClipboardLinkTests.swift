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

@Test func aCopyMadeAtTheSameMomentEndsTheSameOnBoth() throws {
    var client = ClipboardLink(isClient: true), server = ClipboardLink(isClient: false)
    let a = try client.copied([.text]), b = try server.copied([.png])
    #expect(try client.receive(b, isAllowed: true, at: 0) == nil)
    let offer = ClipboardOffer(change: 1, formats: [.text])
    #expect(try server.receive(a, isAllowed: true, at: 0) == .offered(offer))
    // The next copy on the server is a new one, not a crossed one.
    let next = try server.copied([.text])
    #expect(try client.receive(next, isAllowed: true, at: 1) == .offered(.init(change: 2, formats: [.text])))
}

@Test func offersCountWhileSharingIsOff() throws {
    var client = ClipboardLink(isClient: true), server = ClipboardLink(isClient: false)
    #expect(try server.receive(client.copied([.text]), isAllowed: false, at: 0) == nil)
    // Allowed now: its copy must not look crossed to the client.
    #expect(try client.receive(server.copied([.text]), isAllowed: true, at: 1)
        == .offered(.init(change: 1, formats: [.text])))
}

@Test func contentsArriveInPartsAndAreChecked() throws {
    var link = ClipboardLink(isClient: false)
    let offer = ClipboardOffer(change: 1, formats: [.text])
    _ = try link.receive(.offer(change: 1, seen: 0, [.text]), isAllowed: true, at: 0)
    func get(_ parts: [String]) throws -> ClipboardLink.Event? {
        #expect(link.fetch(.text, of: offer, at: 0) == .request(change: 1, .text, onlyIfSmall: false))
        #expect(link.fetch(.png, of: offer, at: 0) == nil)
        var last: ClipboardLink.Event?
        for (index, part) in parts.enumerated() {
            last = try link.receive(
                .data(change: 1, .text, Data(part.utf8), isLast: index == parts.count - 1),
                isAllowed: true, at: 0)
        }
        return last
    }
    #expect(try get(["ab", "c\n"]) == .fetched(offer, .text, .success(Data("abc\n".utf8))))
    #expect(try get(["a\r"]) == .fetched(offer, .text, .failure(.invalid)))
    // Nothing was asked for.
    #expect(throws: InputStreamError.self) {
        try link.receive(.data(change: 1, .text, Data([65]), isLast: true), isAllowed: true, at: 0)
    }
}

@Test func moreThanWasAskedForIsRefused() throws {
    var link = ClipboardLink(isClient: false)
    let offer = ClipboardOffer(change: 1, formats: [.text])
    _ = link.fetch(.text, of: offer, onlyIfSmall: true, at: 0)
    let part = Data(repeating: 65, count: 65_536)
    #expect(try link.receive(.data(change: 1, .text, part, isLast: false), isAllowed: true, at: 0) == nil)
    #expect(throws: InputStreamError.self) {
        try link.receive(.data(change: 1, .text, Data([65]), isLast: true), isAllowed: true, at: 0)
    }
}

@Test func aSlowFetchIsCancelledAndItsRestIgnored() throws {
    var link = ClipboardLink(isClient: false)
    let offer = ClipboardOffer(change: 1, formats: [.png])
    _ = link.fetch(.png, of: offer, at: 0)
    #expect(link.tick(at: 4.9) == nil)
    let late = link.tick(at: 5.1)
    let (message, event) = try #require(late)
    #expect(message == .cancel(change: 1, .png))
    #expect(event == .fetched(offer, .png, .failure(.tooSlow)))
    #expect(link.tick(at: 20) == nil)
    #expect(link.fetch(.png, of: offer, at: 20) == nil)  // The peer has still to finish.
    #expect(try link.receive(.data(change: 1, .png, Data([1]), isLast: false), isAllowed: true, at: 20) == nil)
    #expect(try link.receive(.refuse(change: 1, .png, .changed), isAllowed: true, at: 20) == nil)
    // Later parts have less time, and everything together 10 seconds.
    _ = link.fetch(.png, of: offer, at: 30)
    for time in [34.0, 35.9, 37.8, 39.7] {
        _ = try link.receive(.data(change: 1, .png, Data([1]), isLast: false), isAllowed: true, at: time)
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
