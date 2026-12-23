import AppKit
import GhostMediaAppleCore
import GhostMediaAppleUI
import GhostMediaClipboard
import GhostMediaInput
import GhostMediaReceiver
import GhostMediaVideo
import SwiftUI

@main
struct GhostMediaMacApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @Environment(\.openWindow) private var openWindow

    private let configuration = HostConfiguration(displayName: "GhostMedia", platform: .macOS)

    var body: some Scene {
        Window("GhostMedia", id: "main") {
            OutputServerRootView(configuration: configuration, model: delegate.model, arrange: arrange)
        }
        .windowResizability(.contentSize)

        Window("Arrange Monitors", id: "arrange") {
            ArrangementView(
                service: delegate.input,
                clientName: delegate.model.pairing?.pairedLabel ?? "Windows client")
        }
        .windowResizability(.contentSize)

        MenuBarExtra {
            OutputServerMenu(
                model: delegate.model,
                arrange: arrange,
                showDetails: {
                    openWindow(id: "main")  // Or brings the open one forward.
                    NSApplication.shared.activate(ignoringOtherApps: true)
                },
                quit: { NSApplication.shared.terminate(nil) }
            )
        } label: {
            menuBarIcon
                .accessibilityLabel("GhostMedia: \(delegate.model.snapshot.statusText)")
        }
    }

    private func arrange() {
        openWindow(id: "arrange")
        NSApplication.shared.activate(ignoringOtherApps: true)
    }

    /// The ghost, faded while nothing is connected; a symbol when paused or failed. macOS shows
    /// its own indicator while the microphone or camera is live.
    private var menuBarIcon: Image {
        let snapshot = delegate.model.snapshot
        if case .failed = snapshot.state { return Image(systemName: delegate.model.menuBarSymbol) }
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
    let model: OutputServerModel
    /// Nil in test mode.
    let input: LiveInput?

    override init() {
        (model, input) = Self.makeModel()
        super.init()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        Self.ignoreInjectedInput()
        // The service belongs to the app, not to a window that can be closed.
        Task { await model.run() }
        if Self.wasOpenedAtLogin { NSApplication.shared.windows.filter(\.canBecomeMain).forEach { $0.close() } }
    }

    /// The window holds the permissions, so a client in control must not reach it.
    private static func ignoreInjectedInput() {
        NSEvent.addLocalMonitorForEvents(matching: [
            .leftMouseDown, .leftMouseUp, .leftMouseDragged, .rightMouseDown, .rightMouseUp,
            .rightMouseDragged, .otherMouseDown, .otherMouseUp, .otherMouseDragged,
            .keyDown, .keyUp, .flagsChanged,
        ]) { event in
            event.cgEvent.map(MacInputEvents.isInjected) ?? false ? nil : event
        }
    }

    /// True only while the launch event is being handled.
    private static var wasOpenedAtLogin: Bool {
        guard let event = NSAppleEventManager.shared().currentAppleEvent,
              event.eventID == kAEOpenApplication else { return false }
        return event.paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue
            == keyAELaunchedAsLogInItem
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        Task {
            await model.stop()
            sender.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    private static func makeModel() -> (OutputServerModel, LiveInput?) {
        do {
            guard CommandLine.arguments.contains("--phase3-test") else {
                let microphone = LiveMicrophone()
                let camera = LiveCamera(capture: AppleCameraCapture())
                let input = LiveInput(
                    injector: GuardedInput(
                        MacInputEvents.live(),
                        helper: Bundle.main.url(forAuxiliaryExecutable: "GhostMediaInputGuard")),
                    environment: MacInputDesk(),
                    requestAccess: MacInputDesk.requestAccess)
                let pasteboard = MacPasteboard()
                let clipboard = LiveClipboard(pasteboard: pasteboard) { pasteboard.askToRead() }
                let pairing = LocalPairing(
                    microphone: microphone, camera: camera, input: input, clipboard: clipboard)
                let model = OutputServerModel(
                    service: try LiveOutputServer(
                        microphone: microphone, camera: camera, input: input,
                        clipboard: clipboard
                    ) {
                        try pairing.receiverConfiguration()
                    },
                    pairing: pairing
                )
                return (model, input)
            }
            let server = try LiveOutputServer { try .phase3Test() }
            return (OutputServerModel(
                service: server,
                warning: "Test mode: using public test keys. Use only on a network you trust."
            ), nil)
        } catch {
            return (OutputServerModel(
                service: nil, unavailableReason: "Audio output is unavailable: \(error)"
            ), nil)
        }
    }
}

extension LiveInput: DeskService {}
