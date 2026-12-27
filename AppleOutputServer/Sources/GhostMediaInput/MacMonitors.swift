import ColorSync
import CoreGraphics
import CryptoKit
import Foundation
import os

/// One of this Mac's monitors, as the arrangement needs it.
public struct MacMonitor: Equatable, Sendable {
    /// Stays the same after a restart, and is never 0.
    public let id: UInt32
    /// In global points with y downward.
    public let frame: CGRect
    /// The panel's own pixels, turned with the screen.
    public let pixels: CGSize

    /// The main one is first, then from left to right. Mirrored copies are left out.
    public static func current() -> [MacMonitor] {
        var displays = [CGDirectDisplayID](repeating: 0, count: 16)
        var count: UInt32 = 0
        // A sleeping display may not count as active, but the client has to arrive to wake it.
        if CGGetActiveDisplayList(16, &displays, &count) != .success || count == 0 {
            guard CGGetOnlineDisplayList(16, &displays, &count) == .success else { return [] }
        }
        let main = CGMainDisplayID()
        let shown = displays.prefix(Int(count))
            .filter { $0 == main || CGDisplayMirrorsDisplay($0) == kCGNullDirectDisplay }
            .map { Shown(display: $0, frame: CGDisplayBounds($0)) }
            .filter { $0.frame.width >= 1 && $0.frame.height >= 1 }
            .sorted {
                if ($0.display == main) != ($1.display == main) { return $0.display == main }
                return ($0.frame.minX, $0.frame.minY) < ($1.frame.minX, $1.frame.minY)
            }
        let known = last.withLock { $0 }
        if known.shown == shown { return known.monitors }
        let names = shown.map { shown -> String in
            guard let uuid = CGDisplayCreateUUIDFromDisplayID(shown.display)?.takeRetainedValue()
            else { return "display \(shown.display)" }
            return CFUUIDCreateString(nil, uuid) as String
        }
        let monitors = zip(shown, ids(for: names)).map { shown, id in
            MacMonitor(
                id: id, frame: shown.frame, pixels: panelPixels(shown.display, shown.frame))
        }
        last.withLock { $0 = (shown, monitors) }
        return monitors
    }

    /// A number for each name, in the same order. Nonzero and unique in the list.
    static func ids(for names: [String]) -> [UInt32] {
        var taken: [UInt32: Int] = [:]
        // Sorted, so that the order in which macOS lists them does not decide a clash.
        for index in names.indices.sorted(by: { (names[$0], $0) < (names[$1], $1) }) {
            var digest = Data(SHA256.hash(data: Data(names[index].utf8)))
            while true {
                let id = digest.prefix(4).reduce(UInt32(0)) { $0 << 8 | UInt32($1) }
                if id != 0, taken[id] == nil {
                    taken[id] = index
                    break
                }
                digest = Data(SHA256.hash(data: digest))
            }
        }
        let byIndex = Dictionary(uniqueKeysWithValues: taken.map { ($1, $0) })
        return names.indices.map { byIndex[$0]! }
    }

    private struct Shown: Equatable {
        let display: CGDirectDisplayID
        let frame: CGRect
    }
    /// Asking for the panel's pixels can take tens of milliseconds, and this is asked for
    /// while the pointer moves, so it is done again only when something changed.
    private static let last = OSAllocatedUnfairLock<(shown: [Shown], monitors: [MacMonitor])>(
        initialState: ([], []))

    /// A scaled Retina mode draws in another size than the panel has, so look for the mode
    /// that macOS marks as the panel's own.
    private static func panelPixels(_ display: CGDirectDisplayID, _ frame: CGRect) -> CGSize {
        let isNative: UInt32 = 0x0200_0000  // kDisplayModeNativeFlag
        let all = [kCGDisplayShowDuplicateLowResolutionModes: kCFBooleanTrue] as CFDictionary
        let modes = CGDisplayCopyAllDisplayModes(display, all) as? [CGDisplayMode] ?? []
        let native = modes.filter { $0.ioFlags & isNative != 0 }
            .max { $0.pixelWidth * $0.pixelHeight < $1.pixelWidth * $1.pixelHeight }
        guard let mode = native ?? CGDisplayCopyDisplayMode(display) else { return frame.size }
        return turned(CGSize(width: mode.pixelWidth, height: mode.pixelHeight), like: frame.size)
    }

    static func turned(_ pixels: CGSize, like size: CGSize) -> CGSize {
        (pixels.width > pixels.height) == (size.width > size.height)
            ? pixels : CGSize(width: pixels.height, height: pixels.width)
    }
}
