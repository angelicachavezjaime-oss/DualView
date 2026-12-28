import AVFoundation
import SwiftUI
import UIKit

@MainActor
final class AppModel: ObservableObject {
    enum Pairing: Equatable {
        case idle
        case working(String)
        case failed(String)
    }

    @Published var settings: Settings { didSet { Store.shared.save(settings) } }
    @Published var pairing = Pairing.idle
    @Published var status: SharingStatus?
    /// Set when a link was opened from outside the app. It only fills in the form.
    @Published var pendingLink: PairingLink?

    let hasGroup = Store.shared.group != nil
    let hasExtension = BroadcastButton.PickerContainer.extensionID() != nil
    @Published var linkWorks = true
    private var sender: Sender?
    private var attempt = UUID()

    init() {
        settings = Store.shared.loadSettings()
        if settings.deviceName.isEmpty { settings.deviceName = UIDevice.current.name }
        Signal.listen { [weak self] signal in
            MainActor.assumeIsolated { self?.heard(signal) }
        }
    }

    func open(_ url: URL) { pendingLink = PairingLink(url.absoluteString) }

    var isSharing: Bool {
        guard let status, Date().timeIntervalSince(status.updated) < 4 else { return false }
        return status.state != Int(DV_S_ENDED.rawValue)
    }

    func cameForward() { linkWorks = Store.shared.openLink(settings) }
    func wentAway() { Store.shared.closeLink() }
    func refreshStatus() {
        status = Store.shared.loadStatus()
        checkCapture()
    }

    // MARK: Progress

    struct Step: Identifiable, Equatable {
        let id = UUID()
        let signal: Signal
        let time = Date()
    }
    @Published var steps: [Step] = []
    @Published var captureIsSilent = false
    private var capturedSince: Date?
    private var lastSignal = Date.distantPast

    private func heard(_ signal: Signal) {
        lastSignal = Date()
        if signal == .launched || (signal == .started && steps.last?.signal != .launched) { steps = [] }
        if steps.last?.signal != signal { steps = Array((steps + [Step(signal: signal)]).suffix(12)) }
    }

    /// iOS says the screen is captured, yet the extension has not said a word.
    private func checkCapture() {
        guard UIScreen.main.isCaptured else { capturedSince = nil; captureIsSilent = false; return }
        let since = capturedSince ?? Date()
        capturedSince = since
        captureIsSilent = Date().timeIntervalSince(since) > 6 && Date().timeIntervalSince(lastSignal) > 6
    }

    // MARK: Microphone

    @Published var microphoneDenied = false
    func setMicrophone(_ on: Bool) {
        microphoneDenied = false
        guard on else { settings.sendMicrophone = false; return }
        Task { @MainActor in
            let allowed = await AVCaptureDevice.requestAccess(for: .audio)
            settings.sendMicrophone = allowed
            microphoneDenied = !allowed
        }
    }

    // MARK: Pairing

    func pair(_ link: PairingLink) {
        attempt = UUID()
        pairing = .working("Looking for the 3DS. If iOS asks, allow DualView to find devices on your network.")
        start(link, attempt: attempt, triesLeft: 8)
    }

    func cancelPairing() {
        attempt = UUID()
        sender = nil
        pairing = .idle
    }

    /// The first connection fails while the Local Network question is on screen, so keep trying briefly.
    private func start(_ link: PairingLink, attempt: UUID, triesLeft: Int) {
        let handlers = Sender.Handlers(
            onEvent: { [weak self] event in
                guard event.ended else { return }
                Task { @MainActor in self?.finished(event, link, attempt: attempt, triesLeft: triesLeft) }
            },
            onPaired: { [weak self] key, name in
                Task { @MainActor in self?.remember(link, key: key, name: name, attempt: attempt) }
            })
        sender = Sender.pair(link, settings: settings, handlers: handlers)
        if sender == nil { pairing = .failed(Sender.describe(DV_E_INTERNAL)) }
    }

    private func finished(_ event: Sender.Event, _ link: PairingLink, attempt: UUID, triesLeft: Int) {
        guard attempt == self.attempt else { return }
        sender = nil
        switch event.status {
        case DV_PAIRED_OK:
            pairing = .idle
        case DV_E_UNREACHABLE where triesLeft > 0:
            Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: 1_500_000_000)
                guard let self, attempt == self.attempt else { return }
                self.start(link, attempt: attempt, triesLeft: triesLeft - 1)
            }
        case DV_E_WRONG_CODE where event.attemptsLeft > 0:
            pairing = .failed("\(Sender.describe(event.status)) Tries left: \(event.attemptsLeft).")
        default:
            pairing = .failed(Sender.describe(event.status))
        }
    }

    private func remember(_ link: PairingLink, key: Data, name: String, attempt: UUID) {
        guard attempt == self.attempt else { return }
        var next = settings
        // the same address, or the same 3DS at a new address, replaces the old entry
        next.viewers.removeAll { $0.host == link.host || $0.key == key }
        let viewer = Viewer(name: name, host: link.host, port: link.port, key: key)
        next.viewers.insert(viewer, at: 0)
        next.selected = viewer.id
        settings = next
    }

    func forget(_ viewer: Viewer) {
        settings.viewers.removeAll { $0.id == viewer.id }
    }
}
