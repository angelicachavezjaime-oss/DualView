import Foundation
#if !os(iOS)
import DualViewCore
#endif

struct PairingLink: Equatable {
    var host: String
    var port: UInt16
    var code: String

    /// Reads the QR code: dualview://pair?h=192.168.1.20&p=5050&c=123456
    init?(_ text: String) {
        guard let parts = URLComponents(string: text), parts.scheme?.lowercased() == "dualview", parts.host == "pair" else { return nil }
        func value(_ name: String) -> String { parts.queryItems?.first { $0.name == name }?.value ?? "" }
        self.init(host: value("h"), port: value("p"), code: value("c"))
    }

    init?(host: String, port: String, code: String) {
        let host = host.trimmingCharacters(in: .whitespaces)
        let code = code.filter { $0 != " " }
        guard PairingLink.isLocalIPv4(host), let port = UInt16(port), port > 0,
              code.count == 6, code.allSatisfy({ $0.isASCII && $0.isNumber }) else { return nil }
        self.host = host
        self.port = port
        self.code = code
    }

    /// Only private and link-local ranges, so a link can never point the app at the internet.
    static func isLocalIPv4(_ text: String) -> Bool {
        let parts = text.split(separator: ".", omittingEmptySubsequences: false)
        let n = parts.compactMap { $0.count <= 3 && $0.allSatisfy({ $0.isASCII && $0.isNumber }) ? UInt8($0) : nil }
        guard parts.count == 4, n.count == 4 else { return false }
        return n[0] == 10 || (n[0] == 172 && (16...31).contains(n[1])) || (n[0] == 192 && n[1] == 168)
            || (n[0] == 169 && n[1] == 254)
    }
}

struct Viewer: Codable, Identifiable, Equatable {
    var id = UUID()
    var name: String
    var host: String
    var port: UInt16
    var key: Data
}

struct Settings: Codable {
    var clientID: Data
    var deviceName = ""
    var viewers: [Viewer] = []
    var selected: UUID?
    var flipLandscape = false
    /// Optional so settings saved by older versions still load.
    private var microphone: Bool?
    var sendMicrophone: Bool {
        get { microphone ?? false }
        set { microphone = newValue }
    }

    init(clientID: Data) { self.clientID = clientID }

    var viewer: Viewer? { viewers.first { $0.id == selected } ?? viewers.first }

    /// Only what one broadcast needs.
    var forBroadcast: Settings {
        var copy = self
        copy.viewers = viewer.map { [$0] } ?? []
        return copy
    }
}

struct SharingStatus: Codable, Equatable {
    var state = 0
    var problem = 0
    var framesPerSecond = 0.0
    var latency = 0
    var quality = 0
    var freeMemoryMB = 0
    var updated = Date.distantPast
}

/// Settings are written by the app and read by the broadcast extension; status goes the other way.
/// The App Group is the normal route. Some installers remove it, so there are three fallbacks:
/// a loopback link while the app is open, a shared keychain item, and the extension's last copy.
final class Store {
    static let shared = Store()
    static let defaultGroup = "group.com.dualview.shared"
    let group: URL?
    private let own: URL?
    private let link = LocalLink()

    init() {
        group = Store.groupCandidates().lazy.compactMap {
            FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: $0)
        }.first
        own = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first?
            .appendingPathComponent("DualView", isDirectory: true)
        if let own { try? FileManager.default.createDirectory(at: own, withIntermediateDirectories: true) }
    }

    // MARK: App

    func loadSettings() -> Settings {
        for folder in [group, own] {
            if let saved: Settings = read("settings.json", in: folder), saved.clientID.count == 16 { return saved }
        }
        return Settings(clientID: Data((0..<16).map { _ in UInt8.random(in: 0...255) }))
    }

    func save(_ settings: Settings) {
        write(settings, "settings.json", in: own)
        write(settings, "settings.json", in: group)
        guard group == nil, let data = try? JSONEncoder().encode(settings.forBroadcast) else { return }
        link.offer(data)
        SharedKeychain.save(data)
    }

    func loadStatus() -> SharingStatus? { group == nil ? link.lastStatus : read("status.json", in: group) }

    /// iOS closes sockets of suspended apps, so this runs each time the app comes forward.
    /// Returns false if the extension would have no way to read the pairing.
    func openLink(_ settings: Settings) -> Bool {
        guard group == nil else { return true }
        save(settings)
        return link.start()
    }
    func closeLink() { link.stop() }

    // MARK: Extension

    func settingsForBroadcast() -> Settings? {
        if group != nil, let found = usable(read("settings.json", in: group)) { Signal.pairingFromGroup.post(); return found }
        for _ in 0..<4 {
            if let data = LocalLink.send(LocalLink.askForSettings), let fresh = usable(decode(data)) {
                write(fresh, "settings.json", in: own)
                Signal.pairingFromApp.post()
                return fresh
            }
            dv_sleep_ms(250)
        }
        if let found = usable(SharedKeychain.load().flatMap({ decode($0) })) { Signal.pairingFromKeychain.post(); return found }
        if let found = usable(read("settings.json", in: own)) { Signal.pairingFromLastTime.post(); return found }
        Signal.noPairing.post()
        return nil
    }

    func save(_ status: SharingStatus) {
        if group != nil { write(status, "status.json", in: group); return }
        guard let data = try? JSONEncoder().encode(status) else { return }
        _ = LocalLink.send(data)
    }

    private func usable(_ settings: Settings?) -> Settings? {
        guard let settings, settings.clientID.count == 16, settings.viewer != nil else { return nil }
        return settings
    }

    // MARK: Files

    /// AltStore and SideStore rename the group when they re-sign and list the new name in Info.plist.
    /// Other tools use whatever groups their signing profile has.
    private static func groupCandidates() -> [String] {
        var bundles = [Bundle.main]
        let parent = Bundle.main.bundleURL.deletingLastPathComponent().deletingLastPathComponent()
        if Bundle.main.bundleURL.pathExtension == "appex", let host = Bundle(url: parent) { bundles.append(host) }
        let listed = bundles.flatMap { $0.object(forInfoDictionaryKey: "ALTAppGroups") as? [String] ?? [] }
        let suffix = (Bundle.main.bundleIdentifier ?? "").split(separator: ".").filter { $0.count == 10 }.map { "\(defaultGroup).\($0)" }
        return listed + suffix + [defaultGroup] + bundles.flatMap(profileGroups)
    }

    private static func profileGroups(_ bundle: Bundle) -> [String] {
        guard let data = try? Data(contentsOf: bundle.bundleURL.appendingPathComponent("embedded.mobileprovision")),
              let start = data.range(of: Data("<?xml".utf8)),
              let end = data.range(of: Data("</plist>".utf8), in: start.lowerBound..<data.endIndex),
              let plist = try? PropertyListSerialization.propertyList(from: data.subdata(in: start.lowerBound..<end.upperBound), format: nil),
              let rights = (plist as? [String: Any])?["Entitlements"] as? [String: Any] else { return [] }
        return (rights["com.apple.security.application-groups"] as? [String] ?? []).filter { !$0.contains("*") }.sorted()
    }

    private func decode<T: Decodable>(_ data: Data) -> T? { try? JSONDecoder().decode(T.self, from: data) }
    private func read<T: Decodable>(_ name: String, in folder: URL?) -> T? {
        guard let url = folder?.appendingPathComponent(name), let data = try? Data(contentsOf: url) else { return nil }
        return decode(data)
    }
    private func write<T: Encodable>(_ value: T, _ name: String, in folder: URL?) {
        guard let url = folder?.appendingPathComponent(name), let data = try? JSONEncoder().encode(value) else { return }
        #if os(iOS)
        try? data.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        #else
        try? data.write(to: url, options: .atomic)
        #endif
    }
}
