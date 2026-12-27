import AppKit
import GhostMediaAppleCore
import SwiftUI

/// The pairing window: this computer's ID, and the one that it is paired with or a form for it.
public struct PairingView: View {
    private let model: OutputServerModel

    @State private var enteredID = ""
    @State private var candidate: String?
    @State private var isConfirmingForget = false
    @State private var role = PairingRole.joins
    @State private var removed: PairedComputer?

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
                if pairing.isHub {
                    hub(pairing.computers)
                    Divider()
                    entry(isHub: true)
                } else if let name = pairing.pairedLabel, let peerID = pairing.pairedPeerID {
                    idBlock("Paired with \(name)", peerID) {
                        Button("Forget…", role: .destructive) { isConfirmingForget = true }
                    }
                } else {
                    entry(isHub: false)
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
        .task { await model.followPairing() }
        .confirmationDialog(
            model.pairing?.isHub == true ? "End this group?" : "Forget this computer?", isPresented: $isConfirmingForget
        ) {
            Button(model.pairing?.isHub == true ? "End Group" : "Forget", role: .destructive) {
                Task { await model.forgetComputer() }
            }
        } message: {
            Text(model.pairing?.isHub == true
                ? "Everything shared with this Mac stops now. To share again, pair the computers again."
                : "This Mac leaves its group. Everything shared with it stops now, until you pair it again.")
        }
        .confirmationDialog(
            "Remove \(removed?.name ?? "")?", isPresented: Binding(get: { removed != nil }, set: { if !$0 { removed = nil } }),
            presenting: removed
        ) { computer in
            Button("Remove", role: .destructive) { Task { await model.removeComputer(peerID: computer.peerID) } }
        } message: { _ in
            Text("It leaves the group with all its connections, and can't come back until you pair it again.")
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

    private func hub(_ computers: [PairedComputer]) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("This computer is the hub").font(.headline)
                Spacer()
                Button("End Group…", role: .destructive) { isConfirmingForget = true }
            }
            ForEach(computers) { computer in
                idBlock(computer.isWaiting ? "Waiting for it to join" : computer.name, computer.peerID) {
                    Button("Remove…", role: .destructive) { removed = computer }
                }
            }
        }
    }

    private func entry(isHub: Bool) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(isHub ? "Add another computer" : "Pair with a computer").font(.headline)
            if !isHub {
                Picker("This computer", selection: $role) {
                    Text("Joins the other computer's group").tag(PairingRole.joins)
                    Text("Is the hub").tag(PairingRole.isHub)
                }
                .pickerStyle(.radioGroup)
            }
            Text((isHub || role == .isHub
                ? "Connections are changed on the hub. On the other computer, choose to join this one's group. "
                : "Connections are changed on the hub, which has to be the other computer. ")
                + "Paste the ID that GhostMedia shows there and click Pair. Enter this computer's ID there too.")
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
            Text(part == .isHub
                ? "Compare every character. That computer may then join this Mac's group. You decide here, "
                    + "under Connections, what the computers use of each other."
                : "Compare every character. This Mac then joins that computer's group. Whoever controls "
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
                    Task { await model.approveComputer(peerID: peerID, as: part) }
                }
            }
        }
        .padding(24)
        .frame(width: 460)
    }

    /// A hub stays one when it adds a computer.
    private var part: PairingRole { model.pairing?.isHub == true ? .isHub : role }

    private struct Candidate: Identifiable { let id: String }
}
