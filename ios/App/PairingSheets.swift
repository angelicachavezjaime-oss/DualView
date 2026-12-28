import AVFoundation
import SwiftUI
import UIKit

struct ManualSheet: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @State private var host: String
    @State private var port: String
    @State private var code: String

    init(link: PairingLink?) {
        _host = State(initialValue: link?.host ?? "")
        _port = State(initialValue: link.map { String($0.port) } ?? "5050")
        _code = State(initialValue: link?.code ?? "")
    }

    private var link: PairingLink? { PairingLink(host: host, port: port, code: code) }
    private var working: Bool { if case .working = model.pairing { return true } else { return false } }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    LabeledContent("Address") {
                        TextField("192.168.1.20", text: $host).keyboardType(.decimalPad).multilineTextAlignment(.trailing)
                    }
                    LabeledContent("Code") {
                        TextField("6 digits", text: $code).keyboardType(.numberPad).multilineTextAlignment(.trailing)
                    }
                    LabeledContent("Port") {
                        TextField("5050", text: $port).keyboardType(.numberPad).multilineTextAlignment(.trailing)
                    }
                } footer: {
                    Text("Copy these from the bottom screen of the 3DS.")
                }
                Section {
                    Button(working ? "Pairing" : "Pair") { if let link { model.pair(link) } }
                        .disabled(link == nil || working)
                } footer: {
                    PairingNote()
                }
            }
            .navigationTitle("Pair with a 3DS")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { model.cancelPairing(); dismiss() } }
            }
        }
        .onAppear { if !working { model.pairing = .idle } }
        .onChange(of: model.settings.viewers) { _ in dismiss() }
    }
}

struct ScannerSheet: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @State private var allowed: Bool?
    @State private var scanned = false

    var body: some View {
        NavigationStack {
            Group {
                switch allowed {
                case .some(true):
                    ZStack(alignment: .bottom) {
                        CameraView(onCode: found).ignoresSafeArea()
                        Group { if scanned { PairingNote() } else { Text("Point the camera at the code on the 3DS.") } }
                            .padding()
                            .frame(maxWidth: .infinity)
                            .background(.regularMaterial)
                    }
                case .some(false):
                    VStack(spacing: 12) {
                        Text("Camera access is off").font(.headline)
                        Text("Turn it on in iOS Settings, or close this and choose Type it in instead.")
                            .multilineTextAlignment(.center).foregroundColor(.secondary)
                        Button("Open Settings") {
                            if let url = URL(string: UIApplication.openSettingsURLString) { UIApplication.shared.open(url) }
                        }
                    }
                    .padding()
                case .none:
                    ProgressView()
                }
            }
            .navigationTitle("Scan the code")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { model.cancelPairing(); dismiss() } }
            }
        }
        .task { allowed = await AVCaptureDevice.requestAccess(for: .video) }
        .onAppear { model.pairing = .idle }
        .onChange(of: model.settings.viewers) { _ in dismiss() }
        .onChange(of: model.pairing) { state in if case .failed = state { rescanSoon() } }
    }

    private func found(_ text: String) {
        guard !scanned, let link = PairingLink(text) else { return }
        scanned = true
        model.pair(link)
    }

    private func rescanSoon() {
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 4_000_000_000)
            scanned = false
        }
    }
}

struct CameraView: UIViewRepresentable {
    let onCode: (String) -> Void

    func makeCoordinator() -> Coordinator { Coordinator(onCode) }
    func makeUIView(context: Context) -> PreviewView {
        let view = PreviewView()
        context.coordinator.start(in: view)
        return view
    }
    func updateUIView(_ view: PreviewView, context: Context) { context.coordinator.onCode = onCode }
    static func dismantleUIView(_ view: PreviewView, coordinator: Coordinator) { coordinator.stop() }

    final class PreviewView: UIView {
        override class var layerClass: AnyClass { AVCaptureVideoPreviewLayer.self }
        var preview: AVCaptureVideoPreviewLayer? { layer as? AVCaptureVideoPreviewLayer }
    }

    final class Coordinator: NSObject, AVCaptureMetadataOutputObjectsDelegate {
        var onCode: (String) -> Void
        private let session = AVCaptureSession()
        private let queue = DispatchQueue(label: "dualview.camera")

        init(_ onCode: @escaping (String) -> Void) { self.onCode = onCode }

        @MainActor func start(in view: PreviewView) {
            guard let camera = AVCaptureDevice.default(for: .video), let input = try? AVCaptureDeviceInput(device: camera),
                  session.canAddInput(input) else { return }
            session.addInput(input)
            let output = AVCaptureMetadataOutput()
            guard session.canAddOutput(output) else { return }
            session.addOutput(output)
            output.setMetadataObjectsDelegate(self, queue: .main)
            if output.availableMetadataObjectTypes.contains(.qr) { output.metadataObjectTypes = [.qr] }
            view.preview?.session = session
            view.preview?.videoGravity = .resizeAspectFill
            queue.async { [session] in session.startRunning() }
        }
        func stop() { queue.async { [session] in session.stopRunning() } }

        func metadataOutput(_ output: AVCaptureMetadataOutput, didOutput objects: [AVMetadataObject], from connection: AVCaptureConnection) {
            guard let text = (objects.first as? AVMetadataMachineReadableCodeObject)?.stringValue else { return }
            onCode(text)
        }
    }
}
