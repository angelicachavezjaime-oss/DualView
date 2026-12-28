import Foundation
#if !os(iOS)
import DualViewCore
#endif

/// Swift face of the C sender engine in core/dv_sender.c.
final class Sender {
    struct Event {
        var state: dv_sender_state
        var status: dv_status
        var attemptsLeft: Int
        var ended: Bool { state == DV_S_ENDED }
    }

    /// Both closures run on the engine's own thread.
    final class Handlers {
        let onEvent: (Event) -> Void
        let onPaired: (Data, String) -> Void
        init(onEvent: @escaping (Event) -> Void, onPaired: @escaping (Data, String) -> Void) {
            self.onEvent = onEvent
            self.onPaired = onPaired
        }
    }

    private let raw: OpaquePointer
    private let handlers: Unmanaged<Handlers>

    static func pair(_ link: PairingLink, settings: Settings, handlers: Handlers) -> Sender? {
        var config = base(settings, host: link.host, port: link.port)
        config.auth_mode = Int32(DV_AUTH_CODE)
        config.purpose = Int32(DV_PURPOSE_PAIR)
        fill(&config.code, with: Data(link.code.utf8))
        return Sender(config, handlers)
    }

    static func stream(to viewer: Viewer, settings: Settings, handlers: Handlers) -> Sender? {
        guard viewer.key.count == 32 else { return nil }
        var config = base(settings, host: viewer.host, port: viewer.port)
        config.auth_mode = Int32(DV_AUTH_PAIRED)
        config.purpose = Int32(DV_PURPOSE_STREAM)
        fill(&config.pair_key, with: viewer.key)
        return Sender(config, handlers)
    }

    private static func base(_ settings: Settings, host: String, port: UInt16) -> dv_sender_config {
        var config = dv_sender_config()
        fill(&config.host, with: Data(host.utf8))
        config.port = port
        fill(&config.client_id, with: settings.clientID)
        withUnsafeMutablePointer(to: &config.name) {
            $0.withMemoryRebound(to: CChar.self, capacity: Int(DV_NAME_SIZE)) { dv_copy_name($0, settings.deviceName) }
        }
        return config
    }

    private init?(_ base: dv_sender_config, _ handlers: Handlers) {
        var config = base
        let box = Unmanaged.passRetained(handlers)
        config.ctx = box.toOpaque()
        config.on_state = { context, state, status, left in
            guard let context else { return }
            Unmanaged<Handlers>.fromOpaque(context).takeUnretainedValue()
                .onEvent(Event(state: state, status: status, attemptsLeft: Int(left)))
        }
        config.on_paired = { context, key, name in
            guard let context, let key, let name else { return }
            Unmanaged<Handlers>.fromOpaque(context).takeUnretainedValue()
                .onPaired(Data(bytes: key, count: 32), String(cString: name))
        }
        guard let started = dv_sender_start(&config) else {
            box.release()
            return nil
        }
        raw = started
        self.handlers = box
    }

    /// Never call from a handler: it waits for the engine's thread to finish.
    deinit {
        dv_sender_stop(raw)
        handlers.release()
    }

    func submit(_ image: dv_nv12) {
        var image = image
        _ = dv_sender_submit(raw, &image)
    }
    func submit(_ sound: dv_pcm) {
        var sound = sound
        dv_sender_submit_audio(raw, &sound)
    }
    func pause(_ paused: Bool) { dv_sender_pause(raw, paused) }
    var stats: dv_sender_stats {
        var result = dv_sender_stats()
        dv_sender_get_stats(raw, &result)
        return result
    }

    static func describe(_ status: dv_status) -> String {
        "\(String(cString: dv_status_text(status))) \(String(cString: dv_status_fix(status)))"
    }

    private static func fill<T>(_ field: inout T, with data: Data) {
        withUnsafeMutableBytes(of: &field) { target in
            for (index, byte) in data.prefix(target.count).enumerated() { target[index] = byte }
        }
    }
}
