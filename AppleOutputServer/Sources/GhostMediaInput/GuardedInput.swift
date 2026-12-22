import Foundation
import GhostMediaProtocolBridge
import os

/// Tells a small separate process what is held down, so that it can release it if this app
/// crashes. The guard hears of a press before it happens and of a release after it, so
/// nothing can be left down without its knowing.
public final class GuardedInput: InputInjector, @unchecked Sendable {
    private static let log = Logger(subsystem: "com.ghostmedia.output-server", category: "input")

    private let injector: any InputInjector
    private let helper: URL?
    private let arguments: [String]
    private let queue = DispatchQueue(label: "com.ghostmedia.input-guard")
    private let lock = NSLock()

    // Guarded by lock.
    private var held: [HeldInput] = []
    private var pipe: FileHandle?
    private var isStarting = false
    private var startedAt = -Double.infinity

    /// `helper` is the guard's program. Without it, input still works but is not guarded.
    public init(_ injector: any InputInjector, helper: URL?, arguments: [String] = []) {
        (self.injector, self.helper, self.arguments) = (injector, helper, arguments)
        lock.withLock { start() }
    }

    public func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {
        injector.move(to: position, countsX: countsX, countsY: countsY, held: held)
    }

    public func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {
        injector.scroll(vertical: vertical, horizontal: horizontal, at: position)
    }

    public func button(
        _ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int
    ) {
        tell(HeldInput(button), isDown: isDown) {
            injector.button(button, isDown: isDown, at: position, clickCount: clickCount)
        }
    }

    public func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) {
        if isRepeat {
            injector.key(key, isDown: isDown, isRepeat: true)
        } else {
            tell(HeldInput(key), isDown: isDown) {
                injector.key(key, isDown: isDown, isRepeat: false)
            }
        }
    }

    /// Whether the guard is there. For tests.
    var isGuarded: Bool { lock.withLock { pipe != nil } }

    /// What the guard sees when this process dies. For tests.
    func disconnect() {
        lock.withLock {
            try? pipe?.close()
            pipe = nil
        }
    }

    private func tell(_ input: HeldInput?, isDown: Bool, _ act: () -> Void) {
        if isDown { note(input, isDown: true) }
        act()
        if !isDown { note(input, isDown: false) }
    }

    private func note(_ input: HeldInput?, isDown: Bool) {
        guard let input else { return }
        lock.withLock {
            held.removeAll { $0 == input }
            if isDown { held.append(input) }
            if let pipe, !Self.write(input.message(isDown: isDown), to: pipe) {
                try? pipe.close()
                self.pipe = nil
            }
            if pipe == nil { start() }
        }
    }

    /// Starts the guard, without making input wait. Called with the lock held.
    private func start() {
        let now = ProcessInfo.processInfo.systemUptime
        guard let helper, !isStarting, now - startedAt > 1 else { return }
        (isStarting, startedAt) = (true, now)
        queue.async { [self] in
            let started = launch(helper)
            lock.withLock {
                isStarting = false
                // It may have missed something while it started.
                if let started, Self.write(held.flatMap { $0.message(isDown: true) }, to: started) {
                    pipe = started
                }
            }
        }
    }

    private func launch(_ helper: URL) -> FileHandle? {
        let input = Pipe()
        let process = Process()
        process.executableURL = helper
        process.arguments = arguments
        process.standardInput = input
        let writing = input.fileHandleForWriting
        // A full or broken pipe must neither block input nor end this app, and no other
        // process may keep the pipe open.
        _ = fcntl(writing.fileDescriptor, F_SETFL, O_NONBLOCK)
        _ = fcntl(writing.fileDescriptor, F_SETNOSIGPIPE, 1)
        _ = fcntl(writing.fileDescriptor, F_SETFD, FD_CLOEXEC)
        do {
            try process.run()
        } catch {
            Self.log.error("the input guard did not start")
            return nil
        }
        try? input.fileHandleForReading.close()
        return writing
    }

    private static func write(_ bytes: [UInt8], to pipe: FileHandle) -> Bool {
        bytes.isEmpty
            || Darwin.write(pipe.fileDescriptor, bytes, bytes.count) == bytes.count
    }
}
