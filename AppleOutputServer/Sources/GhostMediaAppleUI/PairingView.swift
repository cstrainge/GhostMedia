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

    private func microphoneControls(_ microphone: MicrophoneStatus) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Let this client use this Mac's microphone", isOn: Binding(
                get: { microphone.isAllowed },
                set: { isAllowed in Task { await model.setMicrophoneAllowed(isAllowed) } }
            ))
            Text("Your Mac listens only while an app on the client is recording.")
                .font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if microphone.isAllowed {
                HStack {
                    Label(
                        microphone.statusText,
                        systemImage: microphone.isMuted ? "mic.slash.fill" : "mic.fill"
                    )
                    .foregroundStyle(microphone.isLive && !microphone.isMuted ? .red : .secondary)
                    Spacer()
                    Button(microphone.isMuted ? "Unmute" : "Mute") { model.toggleMicrophoneMute() }
                }
            }
        }
    }

    private func cameraControls(_ camera: CameraStatus) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Let this client use this Mac's camera", isOn: Binding(
                get: { camera.isAllowed },
                set: { isAllowed in Task { await model.setCameraAllowed(isAllowed) } }
            ))
            Text("The camera is on only while an app on the client is using it.")
                .font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if camera.isAllowed {
                HStack {
                    Label(camera.statusText, systemImage: "video.fill")
                        .foregroundStyle(camera.isLive ? .red : .secondary)
                    Spacer()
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
        }
    }

    private func controlControls(_ control: ControlStatus) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Let this client control this Mac with its mouse and keyboard", isOn: Binding(
                get: { control.isAllowed },
                set: { isAllowed in Task { await model.setControlAllowed(isAllowed) } }
            ))
            Text("Anyone using the client can then do almost anything on this Mac. Use this Mac's "
                + "own mouse or keyboard to take control back.")
                .font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if control.isAllowed {
                HStack {
                    Label(control.statusText, systemImage: "cursorarrow")
                        .foregroundStyle(control.isControlling ? .red : .secondary)
                    Spacer()
                    Button("Arrange Monitors…") { arrange() }
                }
            }
        }
    }

    private func clipboardControls(_ clipboard: ClipboardStatus) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Share the clipboard with this client", isOn: Binding(
                get: { clipboard.isAllowed },
                set: { isAllowed in Task { await model.setClipboardAllowed(isAllowed) } }
            ))
            Text("Text and images you copy on one computer can be pasted on the other. Files, and "
                + "passwords that an app marks as secret, are not shared.")
                .font(.callout).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if clipboard.isAllowed {
                if !clipboard.mayRead {
                    Text("To share what you copy on this Mac, set GhostMedia to Allow in System "
                        + "Settings, under Privacy & Security, Paste from Other Apps.")
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let problem = clipboard.problem {
                    Label(problem, systemImage: "doc.on.clipboard").foregroundStyle(.secondary)
                }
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
            Text("Compare every character. \(label) will be able to connect and play its "
                + "sound on this Mac. It gets no access to your microphone or camera, and can't control "
                + "this Mac.")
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
