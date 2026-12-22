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
        .defaultSize(width: 560, height: 460)

        MenuBarExtra {
            OutputServerMenu(model: delegate.model) { NSApplication.shared.terminate(nil) }
        } label: {
            menuBarIcon
                .accessibilityLabel("GhostMedia: \(delegate.model.snapshot.statusText)")
        }
    }

    /// The ghost, faded while nothing is connected; a symbol when the microphone is live, or
    /// when paused or failed.
    private var menuBarIcon: Image {
        let snapshot = delegate.model.snapshot
        if case .failed = snapshot.state { return Image(systemName: delegate.model.menuBarSymbol) }
        if let microphone = snapshot.microphone, microphone.isLive, !microphone.isMuted {
            return Image(systemName: "mic.fill")
        }
        if snapshot.isPaused { return Image(systemName: "speaker.slash") }
        let isConnected = switch snapshot.state {
        case .connected, .streaming: true
        default: false
        }
        guard let icon = isConnected ? Self.ghost : Self.fadedGhost else {
            return Image(systemName: delegate.model.menuBarSymbol)  // Not run from the app bundle.
        }
        return Image(nsImage: icon)
    }

    private static let ghost = templateGhost(opacity: 1)
    private static let fadedGhost = templateGhost(opacity: 0.5)

    private static func templateGhost(opacity: CGFloat) -> NSImage? {
        guard let source = Bundle.main.image(forResource: "MenuBarTemplate") else { return nil }
        let image = NSImage(size: source.size, flipped: false) { bounds in
            source.draw(in: bounds, from: .zero, operation: .sourceOver, fraction: opacity)
            return true
        }
        image.isTemplate = true
        return image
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
        do {
            guard CommandLine.arguments.contains("--phase3-test") else {
                let microphone = LiveMicrophone()
                let pairing = LocalPairing(microphone: microphone)
                return OutputServerModel(
                    service: try LiveOutputServer(microphone: microphone) {
                        try pairing.receiverConfiguration()
                    },
                    pairing: pairing
                )
            }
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
