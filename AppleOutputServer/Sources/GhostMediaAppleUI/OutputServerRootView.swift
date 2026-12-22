import AppKit
import GhostMediaAppleCore
import SwiftUI

public struct OutputServerRootView: View {
    private let configuration: HostConfiguration
    private let model: OutputServerModel

    public init(configuration: HostConfiguration, model: OutputServerModel) {
        self.configuration = configuration
        self.model = model
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack(spacing: 16) {
                Image(nsImage: NSApplication.shared.applicationIconImage)
                    .resizable()
                    .frame(width: 64, height: 64)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 4) {
                    Text(configuration.displayName).font(.title.bold())
                    Text(model.snapshot.statusText).foregroundStyle(.secondary)
                }
                Spacer()
                Button(model.snapshot.isPaused ? "Start Audio" : "Pause Audio") {
                    model.togglePause()
                }
                .disabled(!model.canControlAudio)
            }

            if let warning = model.warning {
                Label(warning, systemImage: "exclamationmark.triangle.fill")
                    .foregroundStyle(.orange)
            }

            if let health = model.snapshot.health {
                Divider()
                Grid(alignment: .leading, horizontalSpacing: 24, verticalSpacing: 8) {
                    row("Packets received", "\(health.receivedPackets)")
                    row("Lost or late packets", "\(health.concealedPackets)")
                    row("Output dropouts", "\(health.outputUnderflows)")
                    row("Buffered audio", "\(Int(health.bufferedMilliseconds.rounded())) ms")
                }
            }
            if model.pairing != nil || model.pairingError != nil {
                Divider()
                PairingView(model: model)
            }
            Divider()
            LoginItemView()
        }
        .padding(28)
        // The window follows this height as sections come and go.
        .frame(width: 580, alignment: .topLeading)
        .fixedSize(horizontal: false, vertical: true)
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
    private let showDetails: () -> Void
    private let quit: () -> Void

    public init(
        model: OutputServerModel, showDetails: @escaping () -> Void, quit: @escaping () -> Void
    ) {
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
        }
        Divider()
        Button("Show Details") { showDetails() }
        Button("Quit") { quit() }
    }
}
