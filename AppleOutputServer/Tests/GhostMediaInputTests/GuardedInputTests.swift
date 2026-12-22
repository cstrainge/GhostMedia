import Foundation
import GhostMediaProtocolBridge
import Testing

@testable import GhostMediaInput

private final class Silent: InputInjector {
    func move(to position: CGPoint, countsX: Int32, countsY: Int32, held: InputButton?) {}
    func scroll(vertical: Int32, horizontal: Int32, at position: CGPoint) {}
    func button(_ button: InputButton, isDown: Bool, at position: CGPoint, clickCount: Int) {}
    func key(_ key: MacKey, isDown: Bool, isRepeat: Bool) {}
}

private func eventually(_ condition: () -> Bool) -> Bool {
    for _ in 0..<250 {
        if condition() { return true }
        Thread.sleep(forTimeInterval: 0.02)
    }
    return false
}

/// Runs the real guard, which writes down what it would release.
private struct Guarded {
    let input: GuardedInput
    let file = FileManager.default.temporaryDirectory.appending(path: "guard-\(UUID().uuidString)")
    var released: String? { try? String(contentsOf: file, encoding: .utf8) }

    init() {
        let tests = Bundle(for: Silent.self)
        input = GuardedInput(
            Silent(),
            helper: tests.bundleURL.deletingLastPathComponent().appending(path: "GhostMediaInputGuard"),
            arguments: ["--record", file.path])
    }
}

@Test func theGuardReleasesWhatACrashedAppHeld() {
    let guarded = Guarded()
    defer { try? FileManager.default.removeItem(at: guarded.file) }
    // The first presses may come before the guard has started.
    guarded.input.key(.modifier(.leftCommand), isDown: true, isRepeat: false)
    guarded.input.button(.left, isDown: true, at: .zero, clickCount: 1)
    #expect(eventually { guarded.input.isGuarded })
    guarded.input.key(.ordinary(0), isDown: true, isRepeat: false)
    guarded.input.key(.ordinary(0), isDown: true, isRepeat: true)
    guarded.input.key(.ordinary(0), isDown: false, isRepeat: false)
    guarded.input.key(.ordinary(13), isDown: true, isRepeat: false)
    guarded.input.key(.capsLock, isDown: true, isRepeat: false)
    guarded.input.disconnect()
    #expect(eventually { guarded.released != nil })
    let lines = guarded.released?.split(separator: "\n") ?? []
    #expect(lines.count == 3)
    #expect(lines.first == "ordinary(13) false")
    #expect(lines.dropFirst().first == "left false")
    #expect(lines.last?.hasSuffix("leftCommand) false") ?? false)
}

@Test func theGuardReleasesNothingAfterAnOrdinaryEnd() {
    let guarded = Guarded()
    defer { try? FileManager.default.removeItem(at: guarded.file) }
    #expect(eventually { guarded.input.isGuarded })
    guarded.input.button(.left, isDown: true, at: .zero, clickCount: 1)
    guarded.input.button(.left, isDown: false, at: .zero, clickCount: 1)
    guarded.input.disconnect()
    #expect(eventually { guarded.released != nil })
    #expect(guarded.released == "")
}

@Test func inputWorksWithoutAGuard() {
    let input = GuardedInput(Silent(), helper: URL(filePath: "/nonexistent"))
    input.button(.left, isDown: true, at: .zero, clickCount: 1)
    input.button(.left, isDown: false, at: .zero, clickCount: 1)
    #expect(!input.isGuarded)
}
