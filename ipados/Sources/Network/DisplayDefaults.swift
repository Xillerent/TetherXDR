import Foundation
import CryptoKit

/// Pairing keys identify the same PC across transports without storing the key here.
enum DisplayDefaults {
    static func hostKey(pairingKey: String) -> String? {
        let key = pairingKey.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard WirelessCrypto.isPairingKey(key) else { return nil }
        return SHA256.hash(data: Data(key.utf8)).map { String(format: "%02x", $0) }.joined()
    }

    static func hostKey(pairingKey: String, targets: [TxdrDisplayTarget]) -> String? {
        if let paired = hostKey(pairingKey: pairingKey) { return paired }
        guard !targets.isEmpty else { return nil }
        let names = targets.map { $0.name.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() }.sorted()
        guard targets.allSatisfy({ isPersistentName($0.name, id: $0.id) }) else { return nil }
        let encoded = try? JSONEncoder().encode(names)
        guard let encoded else { return nil }
        return "displays:" + SHA256.hash(data: encoded).map { String(format: "%02x", $0) }.joined()
    }

    static func entries(defaults: UserDefaults = .standard) -> [String: String] {
        defaults.dictionary(forKey: "TetherXDR.defaultDisplays") as? [String: String] ?? [:]
    }

    static func load(_ host: String, defaults: UserDefaults = .standard) -> String? {
        defaults.dictionary(forKey: "TetherXDR.defaultDisplays")?[host] as? String
    }

    static func save(_ id: String?, host: String, defaults: UserDefaults = .standard) {
        var entries = defaults.dictionary(forKey: "TetherXDR.defaultDisplays") as? [String: String] ?? [:]
        entries[host] = id
        defaults.set(entries, forKey: "TetherXDR.defaultDisplays")
    }

    static func isPersistentName(_ name: String, id: String) -> Bool {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        return !trimmed.isEmpty && trimmed != id && trimmed.utf8.first != 92
    }

    static func canSave(_ target: TxdrDisplayTarget, targets: [TxdrDisplayTarget]) -> Bool {
        isPersistentName(target.name, id: target.id) && targets.filter { $0.name == target.name }.count == 1
    }

    static func resolve(_ id: String?, targets: [TxdrDisplayTarget]) -> TxdrDisplaySelection? {
        guard let id, !id.isEmpty else { return nil }
        let matches = targets.filter { $0.name == id }
        guard matches.count == 1, canSave(matches[0], targets: targets) else { return nil }
        return TxdrDisplaySelection(id: matches[0].id)
    }
}
