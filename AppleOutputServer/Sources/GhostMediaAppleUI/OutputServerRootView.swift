import AppKit
import GhostMediaAppleCore
import SwiftUI

/// The other windows, which the menu and the status window open.
public struct WindowActions {
    var status: () -> Void
    var connections: () -> Void
    var arrange: () -> Void
    var pair: () -> Void

    public init(
        status: @escaping () -> Void, connections: @escaping () -> Void, arrange: @escaping () -> Void,
        pair: @escaping () -> Void
    ) {
        (self.status, self.connections, self.arrange, self.pair) = (status, connections, arrange, pair)
    }
}

/// The status window, laid out like the one on Windows: what each device is doing, the sound's
/// figures, and the way to everything else.
public struct OutputServerRootView: View {
    private let configuration: HostConfiguration
    private let model: OutputServerModel
    private let open: WindowActions

    @Environment(\.openURL) private var openURL

    public init(configuration: HostConfiguration, model: OutputServerModel, open: WindowActions) {
        (self.configuration, self.model, self.open) = (configuration, model, open)
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 14) {
                Image(nsImage: NSApplication.shared.applicationIconImage)
                    .resizable()
                    .frame(width: 44, height: 44)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 2) {
                    Text(configuration.displayName).font(.title2.bold())
                    Text(model.snapshot.statusText).foregroundStyle(.secondary)
                }
            }
            if let warning = model.warning {
                Label(warning, systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
            }
            Divider()
            if model.pairing?.pairedPeerID != nil {
                devices
                Divider()
            }
            if let error = model.pairingError {
                Label(error, systemImage: "exclamationmark.circle").foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let health = model.health { figures(health) }
            Text(model.pairing?.pairedLabel.map { "Paired with \($0)" } ?? "Not paired with a computer yet")
            if model.warning == nil { LoginItemView() }  // Not for a trial.
            Divider()
            HStack {
                Button("Connections…") { open.connections() }
                Button("Arrange Monitors…") { open.arrange() }
                Spacer()
                Button("Pair with a Computer…") { open.pair() }
            }
        }
        .padding(20)
        // The window follows this height as sections come and go.
        .frame(width: 560, alignment: .topLeading)
        .fixedSize(horizontal: false, vertical: true)
    }

    private func figures(_ health: OutputServerHealth) -> some View {
        Grid(alignment: .leading, horizontalSpacing: 20, verticalSpacing: 6) {
            GridRow {
                figure("Packets received", "\(health.receivedPackets)")
                figure("Lost or late", "\(health.concealedPackets)")
            }
            GridRow {
                figure("Buffered sound", "\(Int(health.bufferedMilliseconds.rounded())) ms")
                figure("Dropouts", "\(health.outputUnderflows)")
            }
        }
        .font(.callout)
    }

    @ViewBuilder private func figure(_ label: String, _ value: String) -> some View {
        Text(label).foregroundStyle(.secondary)
        Text(value).monospacedDigit().frame(minWidth: 90, alignment: .leading)
    }

    // MARK: What each device is doing

    private var devices: some View {
        VStack(alignment: .leading, spacing: 8) {
            row("Sound", model.soundText, symbol: model.snapshot.isPaused ? "speaker.slash.fill" : "speaker.wave.2.fill") {
                Button(model.snapshot.isPaused ? "Start" : "Pause") { model.togglePause() }
                    .disabled(!model.canControlAudio)
                    .accessibilityLabel(model.snapshot.isPaused ? "Start sound" : "Pause sound")
            }
            if let microphone = model.snapshot.microphone {
                row("Microphone", microphone.statusText, symbol: microphone.isMuted || !microphone.isAllowed ? "mic.slash.fill" : "mic.fill",
                    isLive: microphone.isLive && !microphone.isMuted, isStopped: !microphone.isAllowed) {
                    if microphone.isAllowed {
                        Button(microphone.isMuted ? "Unmute" : "Mute") { model.toggleMicrophoneMute() }
                    }
                    stop(.microphone, isStopped: !microphone.isAllowed)
                }
            }
            if let camera = model.snapshot.camera {
                row("Camera", camera.statusText, symbol: camera.isAllowed ? "video.fill" : "video.slash.fill",
                    isLive: camera.isLive, isStopped: !camera.isAllowed) {
                    if camera.isAllowed, camera.cameras.count > 1 { cameraPicker(camera) }
                    stop(.camera, isStopped: !camera.isAllowed)
                }
            }
            if let control = model.snapshot.control {
                row("Mouse and keyboard", control.statusText, symbol: "cursorarrow",
                    isLive: control.isControlling, isStopped: !control.isAllowed) {
                    if control.isAllowed, !control.hasPermission {
                        Button("Open System Settings…") {
                            openURL(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")!)
                        }
                        .help("Turn on \(PairingInputError.appName) under Accessibility.")
                    }
                    stop(.control, isStopped: !control.isAllowed)
                }
            }
            if let clipboard = model.snapshot.clipboard {
                row("Clipboard", clipboard.statusText, symbol: "doc.on.clipboard", isStopped: !clipboard.isAllowed) {
                    stop(.clipboard, isStopped: !clipboard.isAllowed)
                }
                if clipboard.isAllowed, !clipboard.mayRead {
                    Text("To share what you copy on this Mac, set \(PairingInputError.appName) to Allow in System "
                        + "Settings, under Privacy & Security, Paste from Other Apps.")
                        .font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    private func row(
        _ name: String, _ status: String, symbol: String, isLive: Bool = false, isStopped: Bool = false,
        @ViewBuilder actions: () -> some View
    ) -> some View {
        HStack(spacing: 8) {
            Image(systemName: symbol).frame(width: 22).accessibilityHidden(true)
            Text(name).frame(width: 140, alignment: .leading)
            Text(status).foregroundStyle(isLive ? .red : .secondary).lineLimit(1).help(status)
            Spacer(minLength: 8)
            actions()
        }
        .foregroundStyle(isStopped ? .secondary : .primary)
        .frame(minHeight: 24)
    }

    /// The routes say who may use something. Here it can only be stopped, and used again.
    private func stop(_ device: StoppableDevice, isStopped: Bool) -> some View {
        Button(isStopped ? "Use Again" : "Stop") { Task { await model.setStopped(device, !isStopped) } }
            .accessibilityLabel("\(isStopped ? "Use" : "Stop") \(device.rawValue)")
            .help(isStopped ? "Let the connections use it again." : "Keep every other computer from using it.")
    }

    private func cameraPicker(_ camera: CameraStatus) -> some View {
        Picker("Camera", selection: Binding(
            get: { camera.selectedID ?? "" }, set: { model.selectCamera(id: $0) }
        )) {
            ForEach(camera.cameras) { Text($0.name).tag($0.id) }
        }
        .labelsHidden()
        .frame(maxWidth: 150)
    }
}

/// The menu in MACOS_UX.md, in the same order as on Windows.
public struct OutputServerMenu: View {
    private let model: OutputServerModel
    private let open: WindowActions
    private let quit: () -> Void

    public init(model: OutputServerModel, open: WindowActions, quit: @escaping () -> Void) {
        (self.model, self.open, self.quit) = (model, open, quit)
    }

    public var body: some View {
        Text(model.snapshot.statusText)
        Divider()
        Button(model.snapshot.isPaused ? "Start Sound" : "Pause Sound") { model.togglePause() }
            .disabled(!model.canControlAudio)
        if let microphone = model.snapshot.microphone, microphone.isAllowed {
            Button(microphone.isMuted ? "Unmute Microphone" : "Mute Microphone") { model.toggleMicrophoneMute() }
        }
        Divider()
        Button("Show Status") { open.status() }
        Button("Connections…") { open.connections() }
        Button("Arrange Monitors…") { open.arrange() }
        Button("Pair with a Computer…") { open.pair() }
        Divider()
        Button("Quit") { quit() }
    }
}
