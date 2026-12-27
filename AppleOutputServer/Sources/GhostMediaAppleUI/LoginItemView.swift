import AppKit
import ServiceManagement
import SwiftUI

/// Whether macOS opens GhostMedia at login. macOS owns the setting, and the owner can also
/// change it in System Settings, so this always shows what macOS reports.
struct LoginItemView: View {
    @State private var status = SMAppService.mainApp.status
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle("Start when I log in", isOn: Binding(
                get: { status == .enabled || status == .requiresApproval }, set: setEnabled
            ))
            if status == .requiresApproval {
                HStack {
                    Text("macOS needs you to allow this in System Settings > General > Login Items.")
                        .font(.callout).foregroundStyle(.secondary)
                    Spacer()
                    Button("Open Settings") { SMAppService.openSystemSettingsLoginItems() }
                }
            }
            if let error {
                Label(error, systemImage: "exclamationmark.circle").foregroundStyle(.red)
            }
        }
        .onAppear(perform: refresh)
        .onReceive(NotificationCenter.default.publisher(
            for: NSApplication.didBecomeActiveNotification
        )) { _ in refresh() }
    }

    private func refresh() { status = SMAppService.mainApp.status }

    private func setEnabled(_ isEnabled: Bool) {
        error = nil
        do {
            if isEnabled {
                try SMAppService.mainApp.register()
            } else {
                try SMAppService.mainApp.unregister()
            }
        } catch {
            self.error = "Could not change this: \(error.localizedDescription)"
        }
        refresh()
        if status == .requiresApproval { error = nil }  // The view explains what to do.
    }
}
