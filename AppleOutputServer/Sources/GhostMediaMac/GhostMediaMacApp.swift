import AppKit
import GhostMediaAppleCore
import GhostMediaAppleSecurity
import GhostMediaAppleUI
import GhostMediaClipboard
import GhostMediaInput
import GhostMediaReceiver
import GhostMediaVideo
import SwiftUI

/// Runs beside an installed version, with nothing in common but the devices.
private let isTrial = Bundle.main.bundleIdentifier == "com.ghostmedia.trial"

@main
struct GhostMediaMacApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @Environment(\.openWindow) private var openWindow

    private static let name = isTrial ? "GhostMedia Trial" : "GhostMedia"
    private let configuration = HostConfiguration(displayName: name, platform: .macOS)

    var body: some Scene {
        Window(Self.name, id: "main") {
            OutputServerRootView(configuration: configuration, model: delegate.model, open: actions)
        }
        .windowResizability(.contentSize)

        Window("Connections", id: "routes") { RoutingView(service: delegate.model.routing, open: actions) }
            .defaultSize(width: 760, height: 560)

        Window("Arrange Monitors", id: "arrange") {
            ArrangementView(
                service: delegate.input,
                clientName: delegate.model.pairing?.pairedLabel
                    ?? delegate.model.pairing?.computers.first { !$0.isWaiting }?.name ?? "The other computer")
        }
        .windowResizability(.contentSize)

        Window("Pair with a Computer", id: "pair") { PairingView(model: delegate.model) }
            .windowResizability(.contentSize)

        MenuBarExtra {
            OutputServerMenu(
                model: delegate.model,
                open: actions,
                quit: { NSApplication.shared.terminate(nil) }
            )
        } label: {
            menuBarIcon
                .accessibilityLabel("GhostMedia: \(delegate.model.snapshot.statusText)")
        }
    }

    private var actions: WindowActions {
        // Opens it, or brings the open one forward.
        func show(_ id: String) {
            openWindow(id: id)
            NSApplication.shared.activate(ignoringOtherApps: true)
        }
        return WindowActions(
            status: { show("main") }, connections: { show("routes") }, arrange: { show("arrange") },
            pair: { show("pair") })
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
    /// Nil without an audio output.
    let input: LiveInput?

    override init() {
        (model, input) = Self.makeModel()
        super.init()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // The service belongs to the app, not to a window that can be closed.
        Task { await model.run() }
        if Self.wasOpenedAtLogin {
            NSApplication.shared.windows.filter(\.canBecomeMain).forEach { $0.close() }
        } else {
            // It has no Dock icon, so macOS does not always bring its window forward.
            NSApplication.shared.activate(ignoringOtherApps: true)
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
            let microphone = LiveMicrophone()
            let camera = LiveCamera(capture: AppleCameraCapture())
            let desk = MacInputDesk()
            let input = LiveInput(
                injector: GuardedInput(
                    MacInputEvents.live(),
                    helper: Bundle.main.url(forAuxiliaryExecutable: "GhostMediaInputGuard")),
                environment: desk,
                source: MacInputSource(pointer: .live(keepsInput: { desk.keepsOwnInput })),
                requestAccess: MacInputDesk.requestAccess, hasAccess: MacInputDesk.hasAccess)
            let pasteboard = MacPasteboard()
            let clipboard = LiveClipboard(pasteboard: pasteboard) { pasteboard.askToRead() }
            let pairing = LocalPairing(
                store: isTrial ? KeychainSecureStore(service: "com.ghostmedia.trial") : KeychainSecureStore(),
                microphone: microphone, camera: camera, input: input, clipboard: clipboard)
            let model = OutputServerModel(
                service: try LiveOutputServer(
                    microphone: microphone, camera: camera, input: input,
                    clipboard: clipboard, name: isTrial ? "GhostMedia trial" : "GhostMedia"
                ) {
                    try isTrial
                        ? pairing.memberConfiguration(tcpPort: 51_857, udpPort: 51_858)
                        : pairing.memberConfiguration()
                },
                pairing: pairing,
                warning: isTrial ? "Trial version. It has its own pairing and settings." : nil
            )
            return (model, input)
        } catch {
            return (OutputServerModel(
                service: nil, unavailableReason: "Audio output is unavailable: \(error)"
            ), nil)
        }
    }
}

extension LiveInput: DeskService {}
