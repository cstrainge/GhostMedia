import AppKit
import GhostMediaInput
import GhostMediaProtocolBridge

// Checks on a real Mac how the target treats a pointer that another process holds the way
// winit games do. It needs Accessibility and moves the pointer only after a click on Start.
// The first argument is the file for the results. With --hold it is the other process.

private func pointer() -> CGPoint { CGEvent(source: nil)?.location ?? .zero }
private func text(_ p: CGPoint) -> String { String(format: "(%.0f, %.0f)", p.x, p.y) }

// MARK: The process that holds the pointer

/// A window that locks the pointer in its centre and gives it an empty picture.
private final class HoldingView: NSView {
    var isHolding = false
    var sum = CGVector.zero, moves = 0
    override func resetCursorRects() {
        addCursorRect(bounds, cursor: isHolding ? Self.empty : .arrow)
    }
    static let empty: NSCursor = {
        let pixels = NSBitmapImageRep(
            bitmapDataPlanes: nil, pixelsWide: 16, pixelsHigh: 16, bitsPerSample: 8,
            samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
            bytesPerRow: 0, bitsPerPixel: 0)!
        let image = NSImage(size: NSSize(width: 16, height: 16))
        image.addRepresentation(pixels)
        return NSCursor(image: image, hotSpot: .zero)
    }()
}

@MainActor private func hold() {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    let window = NSWindow(
        contentRect: NSRect(x: 0, y: 0, width: 800, height: 500), styleMask: [.titled],
        backing: .buffered, defer: false)
    let view = HoldingView()
    window.title = "GhostMedia Pointer Test: pretend game"
    window.contentView = view
    window.acceptsMouseMovedEvents = true
    window.center()
    window.makeKeyAndOrderFront(nil)
    app.activate(ignoringOtherApps: true)
    NSEvent.addLocalMonitorForEvents(matching: [.mouseMoved]) { event in
        view.sum.dx += event.deltaX
        view.sum.dy += event.deltaY
        view.moves += 1
        return event
    }
    func say(_ line: String) {
        print(line)
        fflush(stdout)
    }
    Thread.detachNewThread {
        while let command = readLine() {
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    switch command {
                    case "grab":  // In the order in which Ork Empire does it.
                        let f = window.frame, top = NSScreen.screens[0].frame.maxY
                        CGWarpMouseCursorPosition(CGPoint(x: f.midX, y: top - f.midY))
                        CGAssociateMouseAndMouseCursorPosition(1)
                        view.isHolding = true
                        window.invalidateCursorRects(for: view)
                        CGAssociateMouseAndMouseCursorPosition(0)
                    case "arrow":  // Locked, but the picture went wrong.
                        view.isHolding = false
                        window.invalidateCursorRects(for: view)
                        CGAssociateMouseAndMouseCursorPosition(0)
                    case "full":
                        window.setFrame(NSScreen.screens[0].frame, display: true)
                    case "type":  // An ordinary text window, which hides the pointer.
                        CGAssociateMouseAndMouseCursorPosition(1)
                        let text = NSTextView(frame: view.bounds)
                        text.string = String(repeating: "Some words to delete. ", count: 60)
                        window.contentView = text
                        window.makeFirstResponder(text)
                        text.setSelectedRange(NSRange(location: 600, length: 0))
                    case "free":
                        CGAssociateMouseAndMouseCursorPosition(1)
                        view.isHolding = false
                        window.invalidateCursorRects(for: view)
                    case "reset": (view.sum, view.moves) = (.zero, 0)
                    default: break
                    }
                    say("\(command) active=\(app.isActive) sum=(\(Int(view.sum.dx)), \(Int(view.sum.dy))) in \(view.moves)")
                }
            }
        }
        exit(0)
    }
    app.run()
}

// MARK: The process that sends movement

private final class Holder {
    private let process = Process()
    private let input = Pipe(), output = Pipe()

    init() throws {
        process.executableURL = Bundle.main.executableURL
        process.arguments = ["--hold"]
        process.standardInput = input
        process.standardOutput = output
        try process.run()
    }
    @discardableResult
    func ask(_ command: String) -> String {
        input.fileHandleForWriting.write(Data((command + "\n").utf8))
        return String(decoding: output.fileHandleForReading.availableData, as: UTF8.self)
            .trimmingCharacters(in: .whitespacesAndNewlines)
    }
    deinit { process.terminate() }
}

/// Runs the real target against whatever is in front, turning left without a pause.
private final class Turner {
    private let desk = MacInputDesk()
    private let mac = MacInputEvents.live()
    private let target: InputTarget
    private var total: Int32 = 0
    private var control: UInt32 = 1
    private(set) var ending = ""

    init() {
        target = InputTarget(
            injector: mac, environment: desk, peerIsClient: true, isControlAllowed: { true })
    }
    private var now: Double { ProcessInfo.processInfo.systemUptime }

    func arrive() throws {
        (total, ending) = (0, "")
        control += 2
        guard let exit = desk.layout?.wholeEdge(.left) else { return }
        target.exits = [exit]
        note(try target.receive(
            InputMessage(control: control, event: .enter(.left, monitor: exit.monitor, position: 32768)), at: now))
    }
    /// Returns the longest that one move took, in milliseconds, and how many took over 10.
    /// Holds keys for a while, as the client does: one press each, and signs of life.
    func hold(_ usages: [UInt32], for seconds: Double) throws {
        func send(_ event: InputEvent) throws {
            note(try target.receive(InputMessage(control: control, event: event), at: now))
        }
        for usage in usages { try send(.key(usagePage: 7, usage: usage, isDown: true)) }
        for _ in 0..<Int(seconds * 50) where target.isControlled {
            try send(.alive(microseconds: 1))
            Thread.sleep(forTimeInterval: 0.02)
        }
        for usage in usages.reversed() { try send(.key(usagePage: 7, usage: usage, isDown: false)) }
    }
    func turn(steps: Int, by counts: Int32 = -30) throws -> (Double, Int) {
        var longest = 0.0, slow = 0
        for _ in 0..<steps where target.isControlled {
            total += counts
            let began = now
            note(try target.receive(
                InputMessage(control: control, event: .move(InputTotals(x: total))), at: now))
            let taken = now - began
            longest = max(longest, taken)
            if taken > 0.01 { slow += 1 }
            Thread.sleep(forTimeInterval: 0.008)
        }
        return (longest * 1_000, slow)
    }
    private func note(_ replies: [InputMessage]) {
        for case .leave(let reason) in replies.map(\.event) { ending = "\(reason)" }
    }
    var isControlled: Bool { target.isControlled }
    var sawHeld: Bool { target.wasPointerHeld }
    func stop() { target.stop() }
}

/// Shows a small window that asks for a key on this Mac's own keyboard.
private func askForKey(_ isAsking: Bool) {
    DispatchQueue.main.async { MainActor.assumeIsolated { probe.askForKey(isAsking) } }
}

private func experiments(report: (String) -> Void) throws {
    func wait(_ seconds: Double) { Thread.sleep(forTimeInterval: seconds) }
    let turner = Turner()

    func check(_ name: String, expectsHeld: Bool, holder: Holder?) throws {
        let before = pointer()
        let (longest, slow) = try turner.turn(steps: 400)
        wait(0.15)
        let isRight = turner.isControlled == expectsHeld && turner.sawHeld == expectsHeld
        report("\(isRight ? "OK   " : "WRONG") \(name): kept \(turner.isControlled) "
            + "\(turner.ending), saw held \(turner.sawHeld), pointer \(text(before)) -> "
            + "\(text(pointer())), slowest \(String(format: "%.1f", longest)) ms, \(slow) over 10 ms; "
            + (holder?.ask("sum") ?? ""))
        turner.stop()
    }

    if !CommandLine.arguments.contains("--typing-only") {
        let holder = try Holder()
        wait(1.5)
        for size in ["window", "full"] {
            if size == "full" {
                holder.ask("full")
                wait(0.5)
            }
            for grab in ["grab", "arrow", "free"] {
                holder.ask("grab")  // Puts the pointer in the middle.
                holder.ask("free")
                holder.ask(grab)
                wait(0.3)
                holder.ask("reset")
                try turner.arrive()
                try check("\(size), \(grab) before arrival", expectsHeld: grab != "free", holder: holder)
            }
            holder.ask("free")
            wait(0.2)
            try turner.arrive()
            wait(0.2)
            _ = try turner.turn(steps: 5, by: 40)
            holder.ask("grab")
            holder.ask("reset")
            try check("\(size), grab after arrival", expectsHeld: true, holder: holder)
            holder.ask("free")
        }
    }
    wait(0.5)

    do {
        let holder = try Holder()
        wait(1.5)
        holder.ask("type")
        for (name, usages) in [
            ("Backspace", [0x2A]), ("Delete", [0x4C]), ("Left", [0x50]), ("a letter", [0x04]),
            ("Shift and a letter", [0xE1, 0x04]), ("Command and Left", [0xE3, 0x50]),
        ] as [(String, [UInt32])] {
            wait(0.2)
            try turner.arrive()
            try turner.hold(usages, for: 3)
            let isKept = turner.isControlled, before = pointer()
            _ = try turner.turn(steps: 30, by: 10)  // Straight after typing.
            wait(0.1)
            let moved = pointer().x - before.x
            report("\(isKept && moved > 100 ? "OK   " : "WRONG") holding \(name): kept \(isKept) "
                + "\(turner.ending), pointer moved \(Int(moved)), saw held \(turner.sawHeld)")
            turner.stop()
        }
        try turner.arrive()
        askForKey(true)
        try turner.hold([], for: 20)
        askForKey(false)
        report("\(turner.ending == "localInput" ? "OK   " : "WRONG") this Mac's own keyboard: \(turner.ending)")
        turner.stop()
    }

    guard CommandLine.arguments.count > 2 else { return }
    let game = Process()
    game.executableURL = URL(filePath: CommandLine.arguments[2])
    game.arguments = ["--no-save", "--possess"]
    // What it prints, beside the results.
    let output = CommandLine.arguments[1] + ".game"
    FileManager.default.createFile(atPath: output, contents: nil)
    game.standardOutput = FileHandle(forWritingAtPath: output)
    game.standardError = game.standardOutput
    try game.run()
    defer { game.terminate() }
    // Loading takes a while. Note when the pointer becomes locked, and whether it stays so.
    let desk = MacInputDesk()
    desk.controlChanged(isControlled: true)
    let began = ProcessInfo.processInfo.systemUptime
    var wasHeld: Bool?, heldFor = 0
    while heldFor < 6, ProcessInfo.processInfo.systemUptime - began < 60 {
        let isHeld = desk.checkPointerHeld()
        if isHeld != wasHeld {
            report("  \(Int(ProcessInfo.processInfo.systemUptime - began)) s: held \(isHeld), pointer "
                + "\(text(pointer())), game in front "
                + "\(NSWorkspace.shared.frontmostApplication?.processIdentifier == game.processIdentifier)")
            wasHeld = isHeld
        }
        heldFor = isHeld ? heldFor + 1 : 0
        wait(0.5)
    }
    desk.controlChanged(isControlled: false)
    for visit in 1...3 {
        try turner.arrive()
        try check("Ork Empire, visit \(visit)", expectsHeld: true, holder: nil)
        wait(0.5)
    }
}

@MainActor private final class Probe: NSObject, NSApplicationDelegate {
    private let window = NSWindow(
        contentRect: NSRect(x: 0, y: 0, width: 520, height: 200), styleMask: [.titled, .closable],
        backing: .buffered, defer: false)
    private let label = NSTextField(wrappingLabelWithString: "")
    private let button = NSButton(title: "Start", target: nil, action: nil)

    func applicationDidFinishLaunching(_ notification: Notification) {
        window.title = "GhostMedia Pointer Test"
        window.isReleasedWhenClosed = false
        label.font = .systemFont(ofSize: 15)
        label.frame = NSRect(x: 25, y: 70, width: 470, height: 110)
        button.frame = NSRect(x: 25, y: 25, width: 120, height: 32)
        button.target = self
        button.action = #selector(start)
        window.contentView?.addSubview(label)
        window.contentView?.addSubview(button)
        window.center()
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
        Task {
            button.isEnabled = false
            label.stringValue = """
                Allow "GhostMedia Pointer Test" under System Settings > Privacy & Security > \
                Accessibility. This window notices when you have.
                """
            while !AXIsProcessTrusted() { try? await Task.sleep(for: .milliseconds(500)) }
            label.stringValue = """
                Click Start, then keep your hands off both mice and keyboards until it \
                asks for one key. A second window and then the game open, and the pointer moves by itself.
                """
            button.isEnabled = true
        }
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func askForKey(_ isAsking: Bool) {
        label.stringValue = isAsking
            ? "Now press the space bar on THIS MAC'S OWN keyboard." : "Thank you. Hands off again."
        label.font = .boldSystemFont(ofSize: 22)
        window.level = .floating
        window.orderFrontRegardless()
    }

    @objc private func start() {
        button.isEnabled = false
        Thread.detachNewThread {
            var lines: [String] = []
            Thread.sleep(forTimeInterval: 1)
            do {
                try experiments { lines.append($0) }
                lines.append("finished")
            } catch { lines.append("stopped: \(error)") }
            let text = lines.joined(separator: "\n") + "\n"
            if CommandLine.arguments.count > 1 {
                try? text.write(toFile: CommandLine.arguments[1], atomically: true, encoding: .utf8)
            } else { print(text) }
            DispatchQueue.main.async { MainActor.assumeIsolated { NSApp.terminate(nil) } }
        }
    }
}

private let probe = Probe()
if CommandLine.arguments.contains("--hold") {
    hold()
} else {
    NSApplication.shared.delegate = probe
    NSApplication.shared.setActivationPolicy(.regular)
    NSApplication.shared.run()
}
