import AppKit
import GhostMediaAppleCore
import SwiftUI

/// This server's ID and that of its paired client, which can be forgotten here.
struct IdentityView: View {
    let model: OutputServerModel

    @State private var isConfirmingForget = false

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            if let pairing = model.pairing {
                idBlock("This server's ID", pairing.localPeerID) {
                    Button("Copy") {
                        NSPasteboard.general.clearContents()
                        NSPasteboard.general.setString(pairing.localPeerID, forType: .string)
                    }
                }
                if let name = pairing.pairedLabel, let peerID = pairing.pairedPeerID {
                    idBlock("Paired with \(name)", peerID) {
                        Button("Forget…", role: .destructive) { isConfirmingForget = true }
                    }
                }
            }
        }
        .confirmationDialog("Forget this client?", isPresented: $isConfirmingForget) {
            Button("Forget", role: .destructive) { Task { await model.forgetClient() } }
        } message: {
            Text("Its audio stops now, and it can't connect again until you pair it again.")
        }
    }

    private func idBlock(
        _ title: String, _ peerID: String, @ViewBuilder action: () -> some View
    ) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(title).font(.headline)
                Spacer()
                action()
            }
            Text(groupedPeerID(peerID)).font(.callout.monospaced()).textSelection(.enabled)
        }
    }
}

/// What the paired client may do, or a form to pair one.
struct ClientView: View {
    let model: OutputServerModel
    let arrange: () -> Void

    @Environment(\.openURL) private var openURL
    @State private var enteredID = ""
    @State private var label = "Windows client"
    @State private var candidate: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            if let pairing = model.pairing {
                if pairing.pairedPeerID != nil {
                    if let microphone = model.snapshot.microphone { microphoneControls(microphone) }
                    if let camera = model.snapshot.camera { cameraControls(camera) }
                    if let control = model.snapshot.control { controlControls(control) }
                    if let clipboard = model.snapshot.clipboard { clipboardControls(clipboard) }
                    Text("The routes on the hub decide which computers use these. Stop keeps all of them "
                        + "out until you choose Use Again here.")
                        .font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                } else {
                    entry
                }
            }
            if let error = model.pairingError {
                Label(error, systemImage: "exclamationmark.circle").foregroundStyle(.red)
            }
        }
        .sheet(item: Binding(
            get: { candidate.map(Candidate.init) }, set: { candidate = $0?.id }
        )) { approval($0.id) }
    }

    /// The routes say who may use something. Here it can only be stopped, and used again.
    private func stoppable(
        _ device: StoppableDevice, _ status: String, symbol: String, isStopped: Bool, isLive: Bool = false,
        @ViewBuilder more: () -> some View = { EmptyView() }
    ) -> some View {
        HStack {
            Label(status, systemImage: symbol).foregroundStyle(isLive ? .red : isStopped ? .secondary : .primary)
            Spacer()
            if !isStopped { more() }
            Button(isStopped ? "Use Again" : "Stop") { Task { await model.setStopped(device, !isStopped) } }
                .accessibilityLabel("\(isStopped ? "Use" : "Stop") \(device.rawValue)")
        }
    }

    private func microphoneControls(_ microphone: MicrophoneStatus) -> some View {
        stoppable(
            .microphone, microphone.statusText,
            symbol: microphone.isMuted || !microphone.isAllowed ? "mic.slash.fill" : "mic.fill",
            isStopped: !microphone.isAllowed, isLive: microphone.isLive && !microphone.isMuted
        ) {
            Button(microphone.isMuted ? "Unmute" : "Mute") { model.toggleMicrophoneMute() }
        }
    }

    private func cameraControls(_ camera: CameraStatus) -> some View {
        stoppable(
            .camera, camera.statusText, symbol: camera.isAllowed ? "video.fill" : "video.slash.fill",
            isStopped: !camera.isAllowed, isLive: camera.isLive
        ) {
            if camera.cameras.count > 1 {
                Picker("Camera", selection: Binding(
                    get: { camera.selectedID ?? "" }, set: { model.selectCamera(id: $0) }
                )) {
                    ForEach(camera.cameras) { Text($0.name).tag($0.id) }
                }
                .labelsHidden()
                .fixedSize()
            }
        }
    }

    private func controlControls(_ control: ControlStatus) -> some View {
        stoppable(
            .control, control.statusText, symbol: "cursorarrow", isStopped: !control.isAllowed,
            isLive: control.isControlling
        ) {
            if control.hasPermission {
                Button("Arrange Monitors…") { arrange() }
            } else {
                Button("Open System Settings…") {
                    openURL(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")!)
                }
                .help("Turn on \(PairingInputError.appName) under Accessibility.")
            }
        }
    }

    private func clipboardControls(_ clipboard: ClipboardStatus) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            stoppable(
                .clipboard, clipboard.isAllowed && clipboard.mayRead ? "Clipboard ready" : clipboard.statusText,
                symbol: "doc.on.clipboard", isStopped: !clipboard.isAllowed)
            if clipboard.isAllowed, !clipboard.mayRead {
                Text("To share what you copy on this Mac, set \(PairingInputError.appName) to Allow in System "
                    + "Settings, under Privacy & Security, Paste from Other Apps.")
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var entry: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Pair with a client").font(.headline)
            Text("Paste the ID that GhostMedia shows on the client and click Pair. Enter this server's ID there too.")
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            TextField("Client's ID", text: $enteredID, axis: .vertical).font(.body.monospaced())
            TextField("Name", text: $label)
            HStack {
                Button("Pair…") { Task { candidate = await model.checkPeerID(enteredID) } }
                    .disabled(enteredID.isEmpty)
                if enteredID.isEmpty {
                    Text("Paste the client's ID first.").font(.callout).foregroundStyle(.secondary)
                }
            }
        }
    }

    private func approval(_ peerID: String) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Does this match the ID on the client?").font(.title2.bold())
            Text(groupedPeerID(peerID)).font(.title3.monospaced()).textSelection(.enabled)
            Text("Compare every character. This Mac then joins that computer's group. Whoever controls "
                + "its hub decides which computers use this Mac's sound, microphone, camera, clipboard, "
                + "mouse and keyboard. You can stop each of them here.")
                .fixedSize(horizontal: false, vertical: true)
            HStack {
                Spacer()
                Button("Cancel", role: .cancel) { candidate = nil }
                    .keyboardShortcut(.cancelAction)
                Button("Approve") {
                    candidate = nil
                    enteredID = ""
                    Task { await model.approveClient(peerID: peerID, label: label) }
                }
            }
        }
        .padding(24)
        .frame(width: 460)
    }

    private struct Candidate: Identifiable { let id: String }
}
