import Foundation
#if canImport(Security)
import Security
#endif
#if !os(iOS)
import DualViewCore
#endif

/// Hands the pairing to the extension over 127.0.0.1 while the app is open. Never reachable
/// from the network. It holds one pairing key, and the 3DS still asks before showing anything.
final class LocalLink {
    static let askForSettings = Data("DualView settings".utf8)
    private let lock = NSLock()
    private var offered = Data()
    private var status: SharingStatus?
    private var server: OpaquePointer?

    var lastStatus: SharingStatus? {
        lock.lock()
        defer { lock.unlock() }
        return status
    }
    func offer(_ data: Data) {
        lock.lock()
        offered = data
        lock.unlock()
    }

    func start() -> Bool {
        stop()
        // Store.shared owns this object for the life of the process
        server = dv_local_start(UInt16(DV_LOCAL_PORT), { context, request, length, reply, capacity in
            guard let context, let request, let reply else { return 0 }
            let answer = Unmanaged<LocalLink>.fromOpaque(context).takeUnretainedValue().answer(Data(bytes: request, count: length))
            guard answer.count <= capacity else { return 0 }
            answer.copyBytes(to: reply, count: answer.count)
            return answer.count
        }, Unmanaged.passUnretained(self).toOpaque())
        return server != nil
    }
    func stop() {
        if let server { dv_local_stop(server) }
        server = nil
    }

    private func answer(_ request: Data) -> Data {
        lock.lock()
        defer { lock.unlock() }
        if request == LocalLink.askForSettings { return offered }
        if let news = try? JSONDecoder().decode(SharingStatus.self, from: request) { status = news }
        return Data("ok".utf8)
    }

    static func send(_ request: Data) -> Data? {
        var reply = [UInt8](repeating: 0, count: Int(DV_LOCAL_MAX))
        let length = dv_local_request(UInt16(DV_LOCAL_PORT), [UInt8](request), request.count, &reply, reply.count, 400)
        return length > 0 ? Data(reply.prefix(Int(length))) : nil
    }
}

/// Works when the installer signs the app and the extension with the same keychain group.
/// No group is named, so each uses its default one; if they differ, the extension finds nothing.
enum SharedKeychain {
    #if canImport(Security)
    private static let item: [CFString: Any] = [kSecClass: kSecClassGenericPassword, kSecAttrService: "DualView", kSecAttrAccount: "broadcast"]
    static func save(_ data: Data) {
        SecItemDelete(item as CFDictionary)
        var new = item
        new[kSecValueData] = data
        new[kSecAttrAccessible] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        SecItemAdd(new as CFDictionary, nil)
    }
    static func load() -> Data? {
        var query = item
        query[kSecReturnData] = true
        var found: CFTypeRef?
        guard SecItemCopyMatching(query as CFDictionary, &found) == errSecSuccess else { return nil }
        return found as? Data
    }
    #else
    static func save(_ data: Data) {}
    static func load() -> Data? { nil }
    #endif
}
