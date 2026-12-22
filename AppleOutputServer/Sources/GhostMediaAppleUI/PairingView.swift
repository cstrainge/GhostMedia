import AppKit
import GhostMediaAppleCore
import SwiftUI

/// Shows this Mac's ID, and approves or forgets the one paired Windows PC.
struct PairingView: View {
    let model: OutputServerModel

    @State private var enteredID = ""
    @State private var label = "Windows PC"
    @State private var candidate: String?
    @State private var isConfirmingForget = false

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            if let pairing = model.pairing {
                idBlock("This Mac's ID", pairing.localPeerID, canCopy: true)
                Divider()
                if let name = pairing.pairedLabel, let peerID = pairing.pairedPeerID {
                    idBlock("Paired with \(name)", peerID, canCopy: false)
                    if let microphone = model.snapshot.microphone { microphoneControls(microphone, name) }
                    Button("Forget This PC…", role: .destructive) { isConfirmingForget = true }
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
        .confirmationDialog("Forget this PC?", isPresented: $isConfirmingForget) {
            Button("Forget", role: .destructive) { Task { await model.forgetClient() } }
        } message: {
            Text("Its audio stops now, and it can't connect again until you pair it again.")
        }
    }

    private func microphoneControls(_ microphone: MicrophoneStatus, _ name: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Let \(name) use this Mac's microphone", isOn: Binding(
                get: { microphone.isAllowed },
                set: { isAllowed in Task { await model.setMicrophoneAllowed(isAllowed) } }
            ))
            Text("Your Mac listens only while an app on \(name) is recording. You choose this "
                + "once, and can turn it off at any time.")
                .font(.callout).foregroundStyle(.secondary)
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

    private var entry: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Pair your Windows PC").font(.headline)
            Text("Paste the ID that GhostMedia shows on your PC, then enter this Mac's ID there.")
                .foregroundStyle(.secondary)
            TextField("PC's ID", text: $enteredID, axis: .vertical).font(.body.monospaced())
            TextField("Name", text: $label)
            Button("Review…") { Task { candidate = await model.checkPeerID(enteredID) } }
                .disabled(enteredID.isEmpty)
        }
    }

    private func approval(_ peerID: String) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Does this match the ID on your PC?").font(.title2.bold())
            Text(groupedPeerID(peerID)).font(.title3.monospaced()).textSelection(.enabled)
            Text("Compare every character. \(label) will be able to connect and play its "
                + "sound on this Mac. It gets no access to your microphone or camera.")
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

    private func idBlock(_ title: String, _ peerID: String, canCopy: Bool) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(title).font(.headline)
                Spacer()
                if canCopy {
                    Button("Copy") {
                        NSPasteboard.general.clearContents()
                        NSPasteboard.general.setString(peerID, forType: .string)
                    }
                }
            }
            Text(groupedPeerID(peerID)).font(.body.monospaced()).textSelection(.enabled)
        }
    }

    private struct Candidate: Identifiable { let id: String }
}
