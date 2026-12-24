import Foundation
import Testing

@testable import GhostMediaReceiver

/// The first encoder of a process makes macOS look up every camera, and that lookup needs one of
/// Swift's shared worker threads. Tests block those threads, and it never ends if all of them wait
/// for it. So such a test begins only after the lookup, and waits for it without a thread.
struct NeedsEncoder: TestTrait, TestScoping {
    func provideScope(
        for test: Test, testCase: Test.Case?, performing function: @Sendable () async throws -> Void
    ) async throws {
        await withCheckedContinuation { ready in
            Thread {
                LiveCamera.warmUp
                ready.resume()
            }.start()
        }
        try await function()
    }
}

extension Trait where Self == NeedsEncoder {
    static var needsEncoder: Self { Self() }
}
