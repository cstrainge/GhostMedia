import AppKit
import GhostMediaAppleCore
import SwiftUI

/// The pairing window: this computer's ID, and the one that it is paired with or a form for it.
public struct PairingView: View {
    private let model: OutputServerModel

    @State private var enteredID = ""
    @State private var candidate: String?
    @State private var isConfirmingForget = false

    public init(model: OutputServerModel) { self.model = model }

    public var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            if let pairing = model.pairing {
                idBlock("This computer's ID", pairing.localPeerID) {
                    Button("Copy") {
                        NSPasteboard.general.clearContents()
                        NSPasteboard.general.setString(pairing.localPeerID, forType: .string)
                    }
                }
                Divider()
                if let name = pairing.pairedLabel, let peerID = pairing.pairedPeerID {
                    idBlock("Paired with \(name)", peerID) {
                        Button("Forget…", role: .destructive) { isConfirmingForget = true }
                    }
                } else {
                    entry
                }
            }
            if let error = model.pairingError {
                Label(error, systemImage: "exclamationmark.circle").foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(20)
        .frame(width: 520, alignment: .topLeading)
        .fixedSize(horizontal: false, vertical: true)
        .confirmationDialog("Forget this computer?", isPresented: $isConfirmingForget) {
            Button("Forget", role: .destructive) { Task { await model.forgetComputer() } }
        } message: {
            Text("Everything shared with it stops now, and it can't connect again until you pair it again.")
        }
        .sheet(item: Binding(
            get: { candidate.map(Candidate.init) }, set: { candidate = $0?.id }
        )) { approval($0.id) }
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
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var entry: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Pair with a computer").font(.headline)
            Text("Paste the ID that GhostMedia shows on the other computer and click Pair. Enter this computer's ID there too.")
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            TextField("The other computer's ID", text: $enteredID, axis: .vertical).font(.body.monospaced())
            HStack {
                Button("Pair…") { Task { candidate = await model.checkPeerID(enteredID) } }
                    .disabled(enteredID.isEmpty)
                if enteredID.isEmpty {
                    Text("Paste the other computer's ID first.").font(.callout).foregroundStyle(.secondary)
                }
            }
        }
    }

    private func approval(_ peerID: String) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Does this match the ID on the other computer?").font(.title2.bold())
                .fixedSize(horizontal: false, vertical: true)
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
                    // The computer tells its own name once it is connected.
                    Task { await model.approveComputer(peerID: peerID) }
                }
            }
        }
        .padding(24)
        .frame(width: 460)
    }

    private struct Candidate: Identifiable { let id: String }
}
