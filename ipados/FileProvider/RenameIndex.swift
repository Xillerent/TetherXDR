import Foundation

// Unchanged paths keep the IDs issued by earlier versions. Only renamed prefixes
// need storage. A vacant name gets its own namespace so reusing it is safe.
final class RenameIndex {
    private let lock = NSLock()
    private let storage: UserDefaults
    private let key: String
    private var paths: [String: String]
    private var identities: [String: String]
    init(_ domain: String, storage: UserDefaults = .standard) {
        self.storage = storage
        key = "renameIndex." + domain
        let values = storage.dictionary(forKey: key) as? [String: String] ?? [:]
        paths = values
        identities = Dictionary(values.map { ($1, $0) }, uniquingKeysWith: { _, b in b })
    }

    private static func translate(_ path: String, using rules: [String: String]) -> String {
        if rules.isEmpty { return path }
        var prefix = path[...]
        while !prefix.isEmpty {
            if let replacement = rules[String(prefix)] {
                return replacement + String(path[prefix.endIndex...])
            }
            guard let slash = prefix.lastIndex(of: "/") else { break }
            prefix = prefix[..<slash]
        }
        return path
    }

    func identity(for path: String) -> String {
        lock.lock(); defer { lock.unlock() }
        return Self.translate(path, using: paths)
    }

    func path(for identity: String) -> String? {
        lock.lock(); defer { lock.unlock() }
        let path = Self.translate(identity, using: identities)
        guard !path.hasPrefix(":"), Self.translate(path, using: paths) == identity else { return nil }
        return path
    }

    func renamed(_ old: String, to new: String) {
        guard old != new else { return }
        lock.lock(); defer { lock.unlock() }
        let identity = Self.translate(old, using: paths)
        var updated = paths.filter { key, _ in
            key != old && !key.hasPrefix(old + "/") && key != new && !key.hasPrefix(new + "/")
        }
        for (key, value) in paths where key.hasPrefix(old + "/") {
            updated[new + String(key.dropFirst(old.count))] = value
        }
        updated[new] = identity
        updated[old] = ":" + UUID().uuidString
        paths = updated
        identities = Dictionary(updated.map { ($1, $0) }, uniquingKeysWith: { _, b in b })
        storage.set(updated, forKey: key)
    }
}
