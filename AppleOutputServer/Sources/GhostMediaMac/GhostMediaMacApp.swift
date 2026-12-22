import AppKit
import GhostMediaAppleCore
import GhostMediaAppleUI
import GhostMediaReceiver
import SwiftUI

@main
struct GhostMediaMacApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate

    private let configuration = HostConfiguration(displayName: "GhostMedia", platform: .macOS)

    var body: some Scene {
        Window("GhostMedia", id: "main") {
            OutputServerRootView(configuration: configuration, model: delegate.model)
        }
        .defaultSize(width: 520, height: 300)

        MenuBarExtra {
            OutputServerMenu(model: delegate.model) { NSApplication.shared.terminate(nil) }
        } label: {
            Image(systemName: delegate.model.menuBarSymbol)
                .accessibilityLabel("GhostMedia: \(delegate.model.snapshot.statusText)")
        }
    }
}

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    let model = makeModel()

    func applicationDidFinishLaunching(_ notification: Notification) {
        // The service belongs to the app, not to a window that can be closed.
        Task { await model.run() }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        Task {
            await model.stop()
            sender.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    private static func makeModel() -> OutputServerModel {
        guard CommandLine.arguments.contains("--phase3-test") else {
            return OutputServerModel(service: nil, unavailableReason: "Pairing is not available yet")
        }
        do {
            let server = try LiveOutputServer { try .phase3Test() }
            return OutputServerModel(
                service: server,
                warning: "Test mode: using public test keys. Use only on a network you trust."
            )
        } catch {
            return OutputServerModel(
                service: nil, unavailableReason: "Audio output is unavailable: \(error)"
            )
        }
    }
}
