import Foundation
import CryptoKit
import Combine

/// Foreground-only, conservative synchronization. Deletions are never propagated.
final class USBFolderSync: ObservableObject {
    static let shared = USBFolderSync()
    static let enabledKey = "USBFolderSync.enabled"
    @Published private(set) var status = ""
    private let queue = DispatchQueue(label: "com.tetherxdr.usb-folder-sync", qos: .utility)
    private let lock = NSLock()
    private var active = false
    private var epoch: UInt64 = 0
    private var link: USBFileLink? // queue-owned
    private var scheduled = false // queue-owned
    private let fm = FileManager.default
    private struct Stamp: Codable {
        var hash: String
        var version: String
    }
    private struct Entry {
        var dir: Bool
        var size: Int64
        var version: String
        var writable: Bool
        var sync: Bool
    }
    private enum Failure: Error { case invalid, stopped, changed, noRoot }

    func setForeground(_ value: Bool) {
        lock.lock()
        active = value
        epoch &+= 1
        lock.unlock()
        queue.async { [weak self] in
            guard let self else { return }
            self.link?.disconnect()
            self.link = nil
            self.scheduled = false
            if value { self.schedule() }
        }
    }

    func settingsChanged() {
        lock.lock()
        epoch &+= 1
        lock.unlock()
        queue.async { [weak self] in
            guard let self else { return }
            self.link?.disconnect()
            self.link = nil
            self.scheduled = false
            self.schedule()
        }
    }

    private func current() -> UInt64? {
        lock.lock()
        defer { lock.unlock() }
        return active && UserDefaults.standard.bool(forKey: Self.enabledKey) ? epoch : nil
    }

    private func check(_ generation: UInt64) throws {
        guard current() == generation else { throw Failure.stopped }
    }

    private func publish(_ message: String) {
        DispatchQueue.main.async { [weak self] in self?.status = message }
    }

    private func schedule() {
        guard !scheduled, let generation = current() else { return }
        scheduled = true
        queue.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self else { return }
            self.scheduled = false
            guard self.current() == generation else { return }
            do {
                try self.sync(generation)
                self.publish("同步完成 / Sync complete")
            } catch Failure.stopped {
            } catch {
                self.link?.disconnect()
                self.link = nil
                self.publish("同步暂停，将自动重试 / Sync paused; retrying")
            }
            if self.current() == generation { self.scheduleLater(generation) }
        }
    }

    private func scheduleLater(_ generation: UInt64) {
        scheduled = true
        queue.asyncAfter(deadline: .now() + 15) { [weak self] in
            guard let self else { return }
            self.scheduled = false
            if self.current() == generation { self.schedule() }
        }
    }

    private func request(_ body: [String: Any], data: Data = Data(), generation: UInt64) throws -> ([String: Any], Data) {
        try check(generation)
        guard let link else { throw Failure.invalid }
        return try link.request(body, data: data)
    }

    private func list(_ path: String, generation: UInt64) throws -> [String: Entry] {
        let (reply, _) = try request(["op": "list", "path": path], generation: generation)
        guard let items = reply["items"] as? [[String: Any]] else { throw Failure.invalid }
        var entries: [String: Entry] = [:]
        for item in items {
            guard let name = item["name"] as? String, validName(name),
                  let dir = item["dir"] as? Bool, let version = item["version"] as? String else { continue }
            entries[name] = Entry(dir: dir, size: (item["size"] as? NSNumber)?.int64Value ?? 0,
                                  version: version, writable: item["write"] as? Bool ?? false,
                                  sync: item["sync"] as? Bool ?? false)
        }
        return entries
    }

    private func validName(_ name: String) -> Bool {
        !name.isEmpty && name != "." && name != ".." && !name.contains("/") &&
        !name.contains("\\") && !name.contains("\0") && !name.hasPrefix(".")
    }

    private func sync(_ generation: UInt64) throws {
        guard let token = USBFiles.token, !token.isEmpty else { throw Failure.invalid }
        if link == nil { link = USBFileLink(port: 27426, token: token) }
        let roots = try list("", generation: generation)
        guard let remote = roots.keys.sorted().first(where: {
            guard let entry = roots[$0] else { return false }
            return entry.dir && entry.sync && entry.writable
        }) else { throw Failure.noRoot }
        let docs = try fm.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        let local = docs.appendingPathComponent("Sync", isDirectory: true)
        try fm.createDirectory(at: local, withIntermediateDirectories: true)
        let support = try fm.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        try fm.createDirectory(at: support, withIntermediateDirectories: true)
        let rootID = SHA256.hash(data: Data((token + "/" + remote).utf8)).map { String(format: "%02x", $0) }.joined()
        let stateURL = support.appendingPathComponent("usb-sync-" + rootID + ".json")
        var stamps = (try? Data(contentsOf: stateURL)).flatMap { try? JSONDecoder().decode([String: Stamp].self, from: $0) } ?? [:]
        defer { if let data = try? JSONEncoder().encode(stamps) { try? data.write(to: stateURL, options: .atomic) } }
        try reconcile(local, remote: remote, relative: "", stamps: &stamps, generation: generation)
    }

    private func hash(_ url: URL) throws -> String {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        var digest = SHA256()
        while let bytes = try file.read(upToCount: 1_048_576), !bytes.isEmpty { digest.update(data: bytes) }
        return digest.finalize().map { String(format: "%02x", $0) }.joined()
    }

    private func reconcile(_ local: URL, remote: String, relative: String,
                           stamps: inout [String: Stamp], generation: UInt64) throws {
        try check(generation)
        let remoteItems = try list(remote, generation: generation)
        let localItems = try fm.contentsOfDirectory(at: local, includingPropertiesForKeys: [.isDirectoryKey, .isSymbolicLinkKey])
        var locals: [String: (URL, Bool)] = [:]
        for url in localItems where validName(url.lastPathComponent) {
            let props = try url.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey])
            if props.isSymbolicLink != true { locals[url.lastPathComponent] = (url, props.isDirectory == true) }
        }
        for name in Set(locals.keys).union(remoteItems.keys).sorted() {
            try check(generation)
            let path = relative.isEmpty ? name : relative + "/" + name
            let remotePath = remote + "/" + name
            let url = local.appendingPathComponent(name)
            let item = remoteItems[name]
            let own = locals[name]
            if item?.dir == true || own?.1 == true {
                guard !(item != nil && item?.dir == false), !(own != nil && own?.1 == false) else { continue }
                if item == nil {
                    _ = try request(["op": "mkdir", "path": remotePath], generation: generation)
                }
                if own == nil { try fm.createDirectory(at: url, withIntermediateDirectories: false) }
                try reconcile(url, remote: remotePath, relative: path, stamps: &stamps, generation: generation)
                continue
            }
            if let item, !item.writable { continue }
            let localHash = try own.map { try hash($0.0) }
            let stamp = stamps[path]
            if let item, let localHash {
                let localChanged = stamp?.hash != localHash
                let remoteChanged = stamp?.version != item.version
                if !localChanged && !remoteChanged { continue }
                if localChanged && remoteChanged {
                    // Preserve local bytes before accepting the remote version.
                    let ext = url.pathExtension
                    let base = url.deletingPathExtension().lastPathComponent
                    let conflict = local.appendingPathComponent(base + " (conflict " + UUID().uuidString + ")" + (ext.isEmpty ? "" : "." + ext))
                    try fm.copyItem(at: url, to: conflict)
                    try download(remotePath, to: url, entry: item, expectedHash: localHash, generation: generation)
                } else if localChanged {
                    let version = try upload(url, to: remotePath, version: item.version, expectedHash: localHash, generation: generation)
                    stamps[path] = Stamp(hash: localHash, version: version)
                    continue
                } else {
                    try download(remotePath, to: url, entry: item, expectedHash: localHash, generation: generation)
                }
                stamps[path] = Stamp(hash: try hash(url), version: item.version)
            } else if let item {
                // A missing local file may be a deletion. Restore it.
                try download(remotePath, to: url, entry: item, expectedHash: nil, generation: generation)
                stamps[path] = Stamp(hash: try hash(url), version: item.version)
            } else if let localHash {
                let version = try upload(url, to: remotePath, version: "", expectedHash: localHash, generation: generation)
                stamps[path] = Stamp(hash: localHash, version: version)
            }
        }
    }

    private func download(_ path: String, to url: URL, entry: Entry, expectedHash: String?, generation: UInt64) throws {
        guard entry.size >= 0 else { throw Failure.invalid }
        let temp = url.deletingLastPathComponent().appendingPathComponent(".usb-" + UUID().uuidString)
        guard fm.createFile(atPath: temp.path, contents: nil) else { throw Failure.invalid }
        defer { try? fm.removeItem(at: temp) }
        let file = try FileHandle(forWritingTo: temp)
        defer { try? file.close() }
        var offset: Int64 = 0
        while offset < entry.size {
            let (_, bytes) = try request(["op": "read", "path": path, "offset": offset, "version": entry.version], generation: generation)
            guard !bytes.isEmpty, bytes.count <= 1_048_576, Int64(bytes.count) <= entry.size - offset else { throw Failure.invalid }
            try file.write(contentsOf: bytes)
            offset += Int64(bytes.count)
        }
        try file.synchronize()
        try check(generation)
        if fm.fileExists(atPath: url.path) {
            guard let expectedHash, try hash(url) == expectedHash else { throw Failure.changed }
            _ = try fm.replaceItemAt(url, withItemAt: temp)
        } else {
            guard expectedHash == nil else { throw Failure.changed }
            try fm.moveItem(at: temp, to: url)
        }
    }

    private func upload(_ url: URL, to path: String, version: String, expectedHash: String, generation: UInt64) throws -> String {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let size = Int64(try url.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0)
        var offset: Int64 = 0
        repeat {
            try check(generation)
            let chunk = try file.read(upToCount: 1_048_576) ?? Data()
            let final = offset + Int64(chunk.count) == size
            guard offset + Int64(chunk.count) <= size, !chunk.isEmpty || final else { throw Failure.changed }
            if final { guard try hash(url) == expectedHash else { throw Failure.changed } }
            let (reply, _) = try request(["op": "write", "path": path, "offset": offset,
                                          "version": version, "total": size, "final": final], data: chunk, generation: generation)
            offset += Int64(chunk.count)
            if final {
                guard let next = reply["version"] as? String else { throw Failure.invalid }
                return next
            }
        } while offset <= size
        throw Failure.invalid
    }
}
