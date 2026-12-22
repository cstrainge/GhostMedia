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
                Image(systemName: model.menuBarSymbol)
                    .font(.system(size: 36))
                    .foregroundStyle(.tint)
                    .frame(width: 56)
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
            Spacer(minLength: 0)
        }
        .padding(28)
        .frame(minWidth: 520, minHeight: 260, alignment: .topLeading)
    }

    private func row(_ label: String, _ value: String) -> some View {
        GridRow {
            Text(label).foregroundStyle(.secondary)
            Text(value).monospacedDigit()
        }
    }
}

/// The three-part menu in MACOS_UX.md: status, pause, and quit.
public struct OutputServerMenu: View {
    private let model: OutputServerModel
    private let quit: () -> Void

    public init(model: OutputServerModel, quit: @escaping () -> Void) {
        self.model = model
        self.quit = quit
    }

    public var body: some View {
        Text("GhostMedia")
        Text(model.snapshot.statusText)
        Divider()
        Button(model.snapshot.isPaused ? "Start Audio" : "Pause Audio") { model.togglePause() }
            .disabled(!model.canControlAudio)
        Button("Quit") { quit() }
    }
}
