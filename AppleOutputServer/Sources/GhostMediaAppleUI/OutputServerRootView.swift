import AppKit
import GhostMediaAppleCore
import SwiftUI

public struct OutputServerRootView: View {
    private let configuration: HostConfiguration
    private let model: OutputServerModel
    private let arrange: () -> Void
    private let showRoutes: () -> Void

    public init(
        configuration: HostConfiguration, model: OutputServerModel,
        arrange: @escaping () -> Void = {}, showRoutes: @escaping () -> Void = {}
    ) {
        self.arrange = arrange
        self.showRoutes = showRoutes
        self.configuration = configuration
        self.model = model
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(spacing: 16) {
                Image(nsImage: NSApplication.shared.applicationIconImage)
                    .resizable()
                    .frame(width: 48, height: 48)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 4) {
                    Text(configuration.displayName).font(.title.bold())
                    Text(model.snapshot.statusText).foregroundStyle(.secondary)
                }
                Spacer()
                Button("Connections…") { showRoutes() }
                Button(model.snapshot.isPaused ? "Start Audio" : "Pause Audio") {
                    model.togglePause()
                }
                .disabled(!model.canControlAudio)
            }

            if let warning = model.warning {
                Label(warning, systemImage: "exclamationmark.triangle.fill")
                    .foregroundStyle(.orange)
            }

            Divider()
            // Side by side, so that the window stays low enough for a small screen.
            HStack(alignment: .top, spacing: 28) {
                VStack(alignment: .leading, spacing: 16) {
                    if model.pairing != nil {
                        IdentityView(model: model)
                        Divider()
                    }
                    if let health = model.health {
                        healthGrid(health)
                        Divider()
                    }
                    if model.warning == nil { LoginItemView() }  // Not for a trial.
                }
                .frame(width: 330, alignment: .leading)
                if model.pairing != nil || model.pairingError != nil {
                    ClientView(model: model, arrange: arrange)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
            }
        }
        .padding(24)
        // The window follows this height as sections come and go.
        .frame(width: 820, alignment: .topLeading)
        .fixedSize(horizontal: false, vertical: true)
    }

    private func healthGrid(_ health: OutputServerHealth) -> some View {
        Grid(alignment: .leading, horizontalSpacing: 24, verticalSpacing: 8) {
            row("Packets received", "\(health.receivedPackets)")
            row("Lost or late packets", "\(health.concealedPackets)")
            row("Output dropouts", "\(health.outputUnderflows)")
            row("Buffered audio", "\(Int(health.bufferedMilliseconds.rounded())) ms")
        }
    }

    private func row(_ label: String, _ value: String) -> some View {
        GridRow {
            Text(label).foregroundStyle(.secondary)
            Text(value).monospacedDigit()
        }
    }
}

/// The menu in MACOS_UX.md: status, pause, the microphone, camera and control if allowed, details, and quit.
public struct OutputServerMenu: View {
    private let model: OutputServerModel
    private let arrange: () -> Void
    private let showRoutes: () -> Void
    private let showDetails: () -> Void
    private let quit: () -> Void

    public init(
        model: OutputServerModel, arrange: @escaping () -> Void = {},
        showRoutes: @escaping () -> Void = {}, showDetails: @escaping () -> Void, quit: @escaping () -> Void
    ) {
        self.arrange = arrange
        self.showRoutes = showRoutes
        self.model = model
        self.showDetails = showDetails
        self.quit = quit
    }

    public var body: some View {
        Text("GhostMedia")
        Text(model.snapshot.statusText)
        Divider()
        Button(model.snapshot.isPaused ? "Start Audio" : "Pause Audio") { model.togglePause() }
            .disabled(!model.canControlAudio)
        if let microphone = model.snapshot.microphone, microphone.isAllowed {
            Divider()
            Text(microphone.statusText)
            Button(microphone.isMuted ? "Unmute Microphone" : "Mute Microphone") {
                model.toggleMicrophoneMute()
            }
        }
        if let camera = model.snapshot.camera, camera.isAllowed {
            Divider()
            Text(camera.statusText)
        }
        if let control = model.snapshot.control, control.isAllowed {
            Divider()
            Text(control.statusText)
            Button("Arrange Monitors…") { arrange() }
        }
        if let clipboard = model.snapshot.clipboard, clipboard.isAllowed {
            Divider()
            Text(clipboard.statusText)
        }
        Divider()
        Button("Connections…") { showRoutes() }
        Button("Show Details") { showDetails() }
        Button("Quit") { quit() }
    }
}
