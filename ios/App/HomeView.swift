import SwiftUI

struct HomeView: View {
    @EnvironmentObject private var model: AppModel
    @State private var showScanner = false
    @State private var showManual = false
    private let clock = Timer.publish(every: 1, on: .main, in: .common).autoconnect()

    var body: some View {
        NavigationStack {
            List {
                if !model.canShareSettings { groupWarning }
                if let viewer = model.settings.viewer {
                    sharing(with: viewer)
                    savedViewers
                } else {
                    welcome
                }
                pairAnother
                options
            }
            .navigationTitle("DualView")
        }
        .onReceive(clock) { _ in model.refreshStatus() }
        .onChange(of: model.pendingLink) { link in
            if link != nil { showManual = true }
        }
        .sheet(isPresented: $showScanner) { ScannerSheet() }
        .sheet(isPresented: $showManual, onDismiss: { model.pendingLink = nil }) { ManualSheet(link: model.pendingLink) }
    }

    private var welcome: some View {
        Section {
            VStack(alignment: .leading, spacing: 8) {
                Text("Show this screen on your 3DS").font(.title2.bold())
                Text("Open DualView on the 3DS, then scan the code on its bottom screen. Both need to be on the same Wi-Fi.")
                    .foregroundColor(.secondary)
            }
            .padding(.vertical, 6)
        }
    }

    private func sharing(with viewer: Viewer) -> some View {
        Section {
            VStack(alignment: .leading, spacing: 4) {
                Text(viewer.name).font(.headline)
                Text(verbatim: viewer.host).font(.subheadline).foregroundColor(.secondary)
            }
            BroadcastButton(title: model.isSharing ? "Stop sharing" : "Start sharing")
                .frame(height: 50)
                .listRowInsets(EdgeInsets(top: 10, leading: 16, bottom: 10, trailing: 16))
            if let status = model.status, model.isSharing || status.state == Int(DV_S_ENDED.rawValue) {
                StatusRow(status: status)
            }
        } footer: {
            Text("Tap Start sharing, choose DualView, then press A on the 3DS. Everything on this screen is shown, including notifications, until you stop.")
        }
    }

    private var savedViewers: some View {
        Section("Saved 3DS systems") {
            ForEach(model.settings.viewers) { viewer in
                Button { model.settings.selected = viewer.id } label: {
                    HStack {
                        Text(viewer.name).foregroundColor(.primary)
                        Text(verbatim: viewer.host).foregroundColor(.secondary)
                        Spacer()
                        if viewer.id == model.settings.viewer?.id { Image(systemName: "checkmark").accessibilityLabel("Selected") }
                    }
                }
                .disabled(model.isSharing)
            }
            .onDelete { offsets in
                offsets.map { model.settings.viewers[$0] }.forEach(model.forget)
            }
        }
    }

    private var pairAnother: some View {
        Section {
            Button { showScanner = true } label: { Label("Scan the code on the 3DS", systemImage: "qrcode.viewfinder") }
            Button { showManual = true } label: { Label("Type it in instead", systemImage: "keyboard") }
        } footer: {
            PairingNote()
        }
        .disabled(model.isSharing)
    }

    private var options: some View {
        Section {
            TextField("Name shown on the 3DS", text: $model.settings.deviceName)
            Toggle("Flip landscape", isOn: $model.settings.flipLandscape)
        } header: {
            Text("Options")
        } footer: {
            Text("Use Flip landscape if the picture is upside down when you turn this device sideways. It applies the next time you start sharing.")
        }
    }

    private var groupWarning: some View {
        Section {
            Label("Sharing won't work with this installation", systemImage: "exclamationmark.triangle.fill").foregroundColor(.orange)
            Text("The tool that installed DualView removed its App Group, so the broadcast can't read your pairing. Reinstall with AltStore or SideStore and keep app extensions when asked.")
                .font(.subheadline)
        }
    }
}

struct PairingNote: View {
    @EnvironmentObject private var model: AppModel
    var body: some View {
        switch model.pairing {
        case .idle: Text("The connection is encrypted and stays on your network.")
        case .working(let text): Text(text)
        case .failed(let text): Text(text).foregroundColor(.red)
        }
    }
}

struct StatusRow: View {
    let status: SharingStatus

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(title).font(.headline)
            if let detail { Text(detail).font(.subheadline).foregroundColor(.secondary) }
        }
        .accessibilityElement(children: .combine)
    }

    private var title: String {
        switch dv_sender_state(rawValue: UInt32(status.state)) {
        case DV_S_CONNECTING: return "Connecting"
        case DV_S_APPROVAL: return "Press A on the 3DS"
        case DV_S_STREAMING: return "Sharing"
        case DV_S_PAUSED: return "Paused"
        case DV_S_RECONNECTING: return "Reconnecting"
        default: return "Sharing ended"
        }
    }

    private var detail: String? {
        switch dv_sender_state(rawValue: UInt32(status.state)) {
        case DV_S_STREAMING:
            return String(format: "%.0f pictures a second, %d ms delay", status.framesPerSecond, status.latency)
        case DV_S_RECONNECTING: return "Trying for up to 30 seconds."
        case DV_S_ENDED: return Sender.describe(dv_status(rawValue: UInt32(status.problem)))
        default: return nil
        }
    }
}
