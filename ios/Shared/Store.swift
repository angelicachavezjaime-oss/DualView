import Foundation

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

    var viewer: Viewer? { viewers.first { $0.id == selected } ?? viewers.first }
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

/// Files in the App Group. The app writes settings, the extension writes status.
final class Store {
    static let shared = Store()
    static let defaultGroup = "group.com.dualview.shared"
    let folder: URL?

    init() {
        folder = Store.groupCandidates().lazy.compactMap {
            FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: $0)
        }.first
    }

    /// AltStore and SideStore rename the group when they re-sign, and list the new name in Info.plist.
    private static func groupCandidates() -> [String] {
        var bundles = [Bundle.main]
        let parent = Bundle.main.bundleURL.deletingLastPathComponent().deletingLastPathComponent()
        if Bundle.main.bundleURL.pathExtension == "appex", let host = Bundle(url: parent) { bundles.append(host) }
        let listed = bundles.flatMap { $0.object(forInfoDictionaryKey: "ALTAppGroups") as? [String] ?? [] }
        // Same scheme without the list: the team ID is added to the bundle ID and to the group.
        let suffix = (Bundle.main.bundleIdentifier ?? "").split(separator: ".").filter { $0.count == 10 }.map { "\(defaultGroup).\($0)" }
        return listed + suffix + [defaultGroup]
    }

    func loadSettings() -> Settings {
        if let saved: Settings = read("settings.json"), saved.clientID.count == 16 { return saved }
        var fresh = Settings(clientID: Data((0..<16).map { _ in UInt8.random(in: 0...255) }))
        fresh.deviceName = "My iPhone or iPad"
        return fresh
    }
    @discardableResult func save(_ settings: Settings) -> Bool { write(settings, "settings.json") }
    func loadStatus() -> SharingStatus? { read("status.json") }
    @discardableResult func save(_ status: SharingStatus) -> Bool { write(status, "status.json") }

    private func read<T: Decodable>(_ name: String) -> T? {
        guard let url = folder?.appendingPathComponent(name), let data = try? Data(contentsOf: url) else { return nil }
        return try? JSONDecoder().decode(T.self, from: data)
    }
    private func write<T: Encodable>(_ value: T, _ name: String) -> Bool {
        guard let url = folder?.appendingPathComponent(name), let data = try? JSONEncoder().encode(value) else { return false }
        #if os(iOS)
        let options: Data.WritingOptions = [.atomic, .completeFileProtectionUntilFirstUserAuthentication]
        #else
        let options: Data.WritingOptions = [.atomic]
        #endif
        return (try? data.write(to: url, options: options)) != nil
    }
}
