import Foundation

/// One-word messages from the broadcast extension to the app, sent as Darwin notifications.
/// They need no App Group, keychain or network, so they work however the app was signed.
enum Signal: String, CaseIterable {
    case launched, started, pairingFromGroup, pairingFromApp, pairingFromKeychain, pairingFromLastTime, noPairing
    case firstPicture, connecting, approval, streaming, paused, reconnecting, ended
    case unreachable, lost, notPaired, busy, denied, timedOut, otherProblem, stopped

    private static let prefix = "com.dualview.signal."

    var text: String {
        switch self {
        case .launched: return "Screen capture part opened"
        case .started: return "Broadcast started"
        case .pairingFromGroup, .pairingFromApp, .pairingFromKeychain, .pairingFromLastTime: return "Found your 3DS pairing"
        case .noPairing: return "Could not read your 3DS pairing"
        case .firstPicture: return "Received the screen from iOS"
        case .connecting: return "Connecting to the 3DS"
        case .approval: return "The 3DS is asking. Press A on it"
        case .streaming: return "Sharing"
        case .paused: return "Paused"
        case .reconnecting: return "Connection dropped, trying again"
        case .ended: return "Sharing ended"
        case .unreachable: return "Problem: the 3DS did not answer"
        case .lost: return "Problem: the connection was lost"
        case .notPaired: return "Problem: the 3DS does not know this device. Scan the code again"
        case .busy: return "Problem: the 3DS is busy with another connection"
        case .denied: return "Problem: the request was turned down on the 3DS"
        case .timedOut: return "Problem: nobody pressed A in time"
        case .otherProblem: return "Problem: something else went wrong"
        case .stopped: return "Capture part closed"
        }
    }

    func post() {
        #if canImport(Darwin)
        CFNotificationCenterPostNotification(CFNotificationCenterGetDarwinNotifyCenter(),
                                             CFNotificationName((Signal.prefix + rawValue) as CFString), nil, nil, true)
        #endif
    }

    /// Calls back on the main thread for the life of the process.
    static func listen(_ handler: @escaping (Signal) -> Void) {
        Signal.handler = handler
        #if canImport(Darwin)
        for signal in allCases {
            CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), nil, { _, _, name, _, _ in
                guard let raw = name?.rawValue as String?, raw.hasPrefix(Signal.prefix),
                      let signal = Signal(rawValue: String(raw.dropFirst(Signal.prefix.count))) else { return }
                DispatchQueue.main.async { Signal.handler?(signal) }
            }, (prefix + signal.rawValue) as CFString, nil, .deliverImmediately)
        }
        #endif
    }
    private static var handler: ((Signal) -> Void)?
}
