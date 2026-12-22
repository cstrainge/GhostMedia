import AppKit
import GhostMediaInput
import GhostMediaProtocolBridge

// Checks on a real Mac what injected mouse events do, above all while an app holds the
// pointer as games do (docs/12 section 6). It needs Accessibility, moves the pointer only
// after someone clicks Start, stays inside its own window, and stops when another mouse
// moves. The first argument is the file for the results.

struct Stopped: Error { let reason: String }

@MainActor
final class Probe: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private let window = NSWindow(
        contentRect: NSRect(x: 0, y: 0, width: 640, height: 420),
        styleMask: [.titled, .closable], backing: .buffered, defer: false)
    private let label = NSTextField(wrappingLabelWithString: "")
    private let button = NSButton(title: "Start", target: nil, action: nil)
    private let mac = MacInputEvents(isScrollingNatural: { false }) { $0.post(tap: .cghidEventTap) }
    private var isRunning = false
    private var isHolding = false
    private var lines: [String] = []

    // What the window received since the last reset.
    private var sumX = 0.0, sumY = 0.0, moves = 0, foreignMoves = 0.0
    private var clicks: [String] = []
    private var scroll = 0.0

    func applicationDidFinishLaunching(_ notification: Notification) {
        window.title = "GhostMedia Pointer Test"
        window.delegate = self
        window.acceptsMouseMovedEvents = true
        label.font = .systemFont(ofSize: 15)
        label.frame = NSRect(x: 30, y: 270, width: 580, height: 120)
        button.frame = NSRect(x: 30, y: 225, width: 120, height: 32)
        button.target = self
        button.action = #selector(start)
        window.contentView?.addSubview(label)
        window.contentView?.addSubview(button)
        window.center()
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        NSEvent.addLocalMonitorForEvents(matching: [
            .mouseMoved, .leftMouseDragged, .leftMouseDown, .leftMouseUp, .scrollWheel,
        ]) { [weak self] event in
            self?.received(event)
            return event
        }
        let options = ["AXTrustedCheckOptionPrompt": true] as CFDictionary
        _ = AXIsProcessTrustedWithOptions(options)
        Task { await waitForPermission() }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
    func applicationWillTerminate(_ notification: Notification) { letGo() }

    private func waitForPermission() async {
        button.isEnabled = false
        while !AXIsProcessTrusted() {
            label.stringValue = """
                Allow "GhostMedia Pointer Test" under System Settings > Privacy & Security > \
                Accessibility. This window notices when you have.
                """
            try? await Task.sleep(for: .milliseconds(500))
        }
        label.stringValue = """
            Click Start, then let go of the mouse and trackpad for about 15 seconds. The \
            pointer moves by itself inside this window and disappears for part of the time.
            """
        button.isEnabled = true
        save("ready")
    }

    @objc private func start() {
        guard !isRunning else { return }
        isRunning = true
        button.isEnabled = false
        lines = []
        Task {
            do {
                try await Task.sleep(for: .seconds(1.5))  // For the hand to leave the mouse.
                try await run()
                lines.append("finished")
                label.stringValue = "Done. Thank you! You can close this window."
            } catch {
                let reason = (error as? Stopped)?.reason ?? "\(error)"
                lines.append("stopped: \(reason)")
                label.stringValue = "Stopped: \(reason). Click Start to try again."
            }
            letGo()
            save(lines.joined(separator: "\n"))
            isRunning = false
            button.isEnabled = true
        }
    }

    private func received(_ event: NSEvent) {
        let isOurs =
            event.cgEvent.map(MacInputEvents.isInjected) ?? false
        switch event.type {
        case .mouseMoved, .leftMouseDragged:
            guard isOurs else {
                foreignMoves += abs(event.deltaX) + abs(event.deltaY)
                return
            }
            moves += 1
            sumX += event.deltaX
            sumY += event.deltaY
            if event.type == .leftMouseDragged, clicks.last != "drag" { clicks.append("drag") }
        case .leftMouseDown where isOurs: clicks.append("down\(event.clickCount)")
        case .leftMouseUp where isOurs: clicks.append("up\(event.clickCount)")
        case .scrollWheel where isOurs: scroll += event.scrollingDeltaY
        default: break
        }
    }

    /// A point in the empty lower half of the window, in global points with y downward.
    private func point(_ x: CGFloat, _ y: CGFloat) -> CGPoint {
        let frame = window.frame
        let top = NSScreen.screens[0].frame.maxY
        return CGPoint(x: frame.minX + x, y: top - frame.minY - y)
    }

    private var pointer: CGPoint { CGEvent(source: nil)?.location ?? .zero }

    private func text(_ point: CGPoint) -> String {
        String(format: "(%.1f, %.1f)", point.x, point.y)
    }

    private func reset() { (sumX, sumY, moves, clicks, scroll) = (0, 0, 0, [], 0) }

    private func settle() async throws {
        try await Task.sleep(for: .milliseconds(250))
        guard foreignMoves < 20 else { throw Stopped(reason: "another mouse or trackpad moved") }
        guard NSApp.isActive else { throw Stopped(reason: "another app came to the front") }
    }

    /// Sends equal moves and reports what arrived.
    private func move(
        _ name: String, count: Int, countsX: Int32, countsY: Int32, every: Duration?,
        to position: (Int) -> CGPoint
    ) async throws {
        try await settle()
        reset()
        let before = pointer
        for step in 1...count {
            mac.move(to: position(step), countsX: countsX, countsY: countsY, held: nil)
            if let every { try await Task.sleep(for: every) }
        }
        let after = pointer
        try await settle()
        let sentX = Int(countsX) * count
        let sentY = Int(countsY) * count
        let isWhole = Int(sumX) == sentX && Int(sumY) == sentY
        lines.append(
            "\(name): \(isWhole ? "ALL ARRIVED" : "DIFFERENT") sent (\(sentX), \(sentY)) in "
                + "\(count), got (\(sumX), \(sumY)) in \(moves); pointer \(text(before)) -> "
                + "\(text(after)) -> \(text(pointer)), last asked \(text(position(count)))")
    }

    private func run() async throws {
        foreignMoves = 0
        let center = point(320, 110)
        mac.move(to: center, countsX: 0, countsY: 0, held: nil)
        try await settle()
        foreignMoves = 0

        try await move(
            "free", count: 100, countsX: 3, countsY: -1, every: .milliseconds(8)
        ) { CGPoint(x: center.x + CGFloat($0), y: center.y - CGFloat($0) / 4) }
        try await move(
            "free, position unchanged as at an edge", count: 100, countsX: 3, countsY: -1,
            every: .milliseconds(8)
        ) { _ in center }

        // Switch the pointer off and lock it. winit locks it too, but gives it an empty picture.
        CGWarpMouseCursorPosition(center)
        NSCursor.hide()
        CGAssociateMouseAndMouseCursorPosition(0)
        isHolding = true
        try await move(
            "held, position unchanged", count: 200, countsX: 5, countsY: -2,
            every: .milliseconds(8)
        ) { _ in center }
        try await move(
            "held, position moving", count: 100, countsX: 5, countsY: 2, every: .milliseconds(8)
        ) { CGPoint(x: center.x + CGFloat($0), y: center.y) }
        try await move(
            "held, 1000 per second", count: 500, countsX: -4, countsY: 1, every: .milliseconds(1)
        ) { _ in center }
        try await move("held, burst", count: 50, countsX: 7, countsY: 3, every: nil) { _ in center }
        letGo()

        try await move(
            "free again", count: 50, countsX: -2, countsY: 0, every: .milliseconds(8)
        ) { CGPoint(x: center.x - CGFloat($0), y: center.y) }

        reset()
        for click in 1...2 {
            mac.button(.left, isDown: true, at: center, clickCount: click)
            try await Task.sleep(for: .milliseconds(40))
            mac.button(.left, isDown: false, at: center, clickCount: click)
            try await Task.sleep(for: .milliseconds(40))
        }
        try await Task.sleep(for: .milliseconds(700))
        mac.button(.left, isDown: true, at: center, clickCount: 1)
        for step in 1...10 {
            mac.move(
                to: CGPoint(x: center.x + CGFloat(step), y: center.y), countsX: 1, countsY: 0,
                held: .left)
            try await Task.sleep(for: .milliseconds(8))
        }
        mac.button(.left, isDown: false, at: center, clickCount: 1)
        for _ in 0..<4 { mac.scroll(vertical: 120, horizontal: 0, at: center) }
        try await settle()
        lines.append("buttons: \(clicks.joined(separator: " "))")
        lines.append("scroll: \(scroll) points for 4 notches up")
        lines.append("other mouse movement: \(foreignMoves)")
    }

    private func letGo() {
        guard isHolding else { return }
        isHolding = false
        CGAssociateMouseAndMouseCursorPosition(1)
        NSCursor.unhide()
    }

    private func save(_ text: String) {
        guard CommandLine.arguments.count > 1 else { return print(text) }
        try? (text + "\n").write(
            toFile: CommandLine.arguments[1], atomically: true, encoding: .utf8)
    }
}

let probe = Probe()
NSApplication.shared.delegate = probe
NSApplication.shared.setActivationPolicy(.regular)
NSApplication.shared.run()
