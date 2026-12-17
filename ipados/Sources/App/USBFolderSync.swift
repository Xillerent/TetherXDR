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
    private var link: USBFileLink? // queue-owned, access under lock when cancelling
    private var seenRoots: Set<String> = []
    private var scheduled = false // queue-owned
    private let fm = FileManager.default
    private struct CachedHash {
        let size: Int
        let modified: Date
        let hash: String
    }
    private var completedRoots: Set<String> = []
    private var reporting = false
    private var progressSupported = false
    private var progressRoot = ""
    private var progressDone: Int64 = 0
    private var progressFiles: Int64 = 0
    private var plannedBytes: Int64 = 0
    private var plannedFiles: Int64 = 0
    private var scanning = false
    private struct Transfer {
        let local: URL
        let path: String
        let remotePath: String
        let url: URL
        let item: Entry?
        let localHash: String?
    }
    private var progressCurrent = ""
    private var lastProgress: TimeInterval = 0
    private var dirtyStamps = 0
    private var hashes: [String: CachedHash] = [:] // queue-owned
    private func localHash(_ url: URL) throws -> String {
        let values = try URL(fileURLWithPath: url.path).resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey])
        if let size = values.fileSize, let modified = values.contentModificationDate {
            if let cached = hashes[url.path], cached.size == size, cached.modified == modified { return cached.hash }
            let digest = try hash(url)
            let after = try URL(fileURLWithPath: url.path).resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey])
            guard after.fileSize == size, after.contentModificationDate == modified else { throw Failure.changed }
            if hashes.count > 100_000 { hashes.removeAll() }
            hashes[url.path] = CachedHash(size: size, modified: modified, hash: digest)
            return digest
        }
        return try hash(url)
    }
    private func clearLink() {
        completedRoots.removeAll()
        lock.lock()
        let old = link
        link = nil
        lock.unlock()
        old?.disconnect()
    }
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
        var rootID: String
    }
    private enum Failure: LocalizedError {
        case invalid, stopped, changed, noRoot, unsafeLink, typeConflict, baseline
        var errorDescription: String? {
            switch self {
            case .unsafeLink: return "同步目录含符号链接 / Symbolic link in sync directory"
            case .typeConflict: return "文件与目录同名冲突 / File and folder name conflict"
            case .baseline: return "同步基线无法保存或读取 / Cannot read or save sync state"
            case .changed: return "文件在同步期间发生变化 / File changed during sync"
            default: return "同步暂停 / Sync paused"
            }
        }
    }

    func setForeground(_ value: Bool) {
        USBFiles.setRefreshing(value)
        lock.lock()
        active = value
        epoch &+= 1
        link?.cancel()
        lock.unlock()
        queue.async { [weak self] in
            guard let self else { return }
            self.clearLink()
            self.scheduled = false
            if value { self.schedule() }
        }
    }

    func settingsChanged() {
        lock.lock()
        epoch &+= 1
        link?.cancel()
        lock.unlock()
        queue.async { [weak self] in
            guard let self else { return }
            self.clearLink()
            self.scheduled = false
            self.schedule()
        }
    }

    private func current() -> UInt64? {
        lock.lock()
        defer { lock.unlock() }
        return active && USBFiles.token != nil ? epoch : nil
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
            guard self.current() == generation else { return }
            self.scheduled = false
            do {
                try self.sync(generation)
                try self.check(generation)
                if UserDefaults.standard.bool(forKey: Self.enabledKey) {
                    self.publish(self.seenRoots.isEmpty ? "已连接，等待同步项目 / Connected, waiting for sync items" : "同步完成 / Sync complete")
                } else { self.publish("文件通道已连接 / Files connected") }
            } catch Failure.stopped {
            } catch {
                self.clearLink()
                self.publish(error.localizedDescription + " · 重试 / Retrying")
            }
            if self.current() == generation { self.scheduleLater(generation) }
        }
    }

    private func scheduleLater(_ generation: UInt64) {
        scheduled = true
        queue.asyncAfter(deadline: .now() + 2) { [weak self] in
            guard let self else { return }
            guard self.current() == generation else { return }
            self.scheduled = false
            self.schedule()
        }
    }

    private func request(_ body: [String: Any], data: Data = Data(), generation: UInt64) throws -> ([String: Any], Data) {
        try check(generation)
        guard let link else { throw Failure.invalid }
        return try link.request(body, data: data)
    }

    private func list(_ path: String, generation: UInt64) throws -> [String: Entry] {
        let (reply, _) = try request(["op": "list", "path": path], generation: generation)
        if path.isEmpty { progressSupported = reply["progressV1"] as? Bool == true }
        guard let items = reply["items"] as? [[String: Any]] else { throw Failure.invalid }
        var entries: [String: Entry] = [:]
        for item in items {
            guard let name = item["name"] as? String, validName(name, top: path.isEmpty),
                  let dir = item["dir"] as? Bool, let version = item["version"] as? String else { continue }
            entries[name] = Entry(dir: dir, size: (item["size"] as? NSNumber)?.int64Value ?? 0,
                                  version: version, writable: item["write"] as? Bool ?? false,
                                  sync: item["sync"] as? Bool ?? false,
                                  rootID: item["rootID"] as? String ?? name)
        }
        return entries
    }

    // Totals are unknown until traversal finishes.
    private func progress(_ phase: String, current path: String? = nil, force: Bool = false, generation: UInt64) throws {
        if let path { progressCurrent = path }
        let now = ProcessInfo.processInfo.systemUptime
        guard reporting, progressSupported, !progressRoot.isEmpty, force || now - lastProgress >= 0.3 else { return }
        lastProgress = now
        _ = try request(["op": "progress", "path": "", "rootID": progressRoot, "phase": phase,
                         "done": progressDone, "total": scanning ? 0 : plannedBytes,
                         "filesDone": progressFiles, "filesTotal": scanning ? 0 : plannedFiles,
                         "current": progressCurrent], generation: generation)
    }

    private func fileFinished(generation: UInt64) throws {
        progressFiles += 1
        try progress("syncing", generation: generation)
    }

    private func saveChanged(_ stamps: [String: Stamp], to url: URL) throws {
        dirtyStamps += 1
        if dirtyStamps >= 64 {
            try save(stamps, to: url)
            dirtyStamps = 0
        }
    }

    private func validName(_ name: String, top: Bool = false) -> Bool {
        !name.isEmpty && name != "." && name != ".." && !name.contains("/") &&
        !name.contains("\\") && !name.contains("\0") && (top || !name.hasPrefix("."))
    }

    private func sync(_ generation: UInt64) throws {
        guard let token = USBFiles.token, !token.isEmpty else { throw Failure.invalid }
        lock.lock()
        if epoch == generation && link == nil { link = USBFileLink(port: 27426, token: token) }
        lock.unlock()
        try check(generation)
        // Keep the authenticated USB session alive even with no active transfers.
        // A root listing exchanges metadata only. Never touch local content while paused.
        let roots = try list("", generation: generation)
        guard UserDefaults.standard.bool(forKey: Self.enabledKey) else { return }
        let docs = try fm.url(for: .documentDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        let base = docs.appendingPathComponent("SyncRoots", isDirectory: true)
        try rejectLink(base)
        try fm.createDirectory(at: base, withIntermediateDirectories: true)
        try rejectLink(base)
        let support = try fm.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        try fm.createDirectory(at: support, withIntermediateDirectories: true)
        let selected = roots.keys.sorted().filter {
            guard let entry = roots[$0] else { return false }
            return entry.sync && entry.writable
        }
        guard !selected.isEmpty else {
            seenRoots.removeAll()
            completedRoots.removeAll()
            return
        }
        // Materialize every new root before starting a potentially large file.
        let ordered = selected.filter { !seenRoots.contains(roots[$0]!.rootID) }
                    + selected.filter { seenRoots.contains(roots[$0]!.rootID) }
        var targets: [(String, URL, URL, String)] = []
        for remote in ordered {
            try check(generation)
            guard let entry = roots[remote] else { continue }
            let rootID = SHA256.hash(data: Data((token + "/" + entry.rootID).utf8)).map { String(format: "%02x", $0) }.joined()
            let local = base.appendingPathComponent(String(remote.unicodeScalars.prefix(48)) + " [" + String(rootID.prefix(16)) + "]", isDirectory: true)
            try rejectLink(local)
            try fm.createDirectory(at: local, withIntermediateDirectories: true)
            try rejectLink(local)
            let stateURL = support.appendingPathComponent("usb-sync-" + rootID + ".json")
            targets.append((remote, local, stateURL, entry.rootID))
        }
        seenRoots = Set(selected.compactMap { roots[$0]?.rootID })
        completedRoots.formIntersection(seenRoots)
        var firstFailure: Error?
        for (remote, local, stateURL, remoteID) in targets {
            try check(generation)
            progressRoot = remoteID
            progressDone = 0
            progressFiles = 0
            plannedBytes = 0
            plannedFiles = 0
            progressCurrent = ""
            dirtyStamps = 0
            scanning = true
            reporting = !completedRoots.contains(remoteID)
            var stamps: [String: Stamp] = [:]
            do {
                try progress("scanning", force: true, generation: generation)
                if fm.fileExists(atPath: stateURL.path) {
                    do { stamps = try JSONDecoder().decode([String: Stamp].self, from: Data(contentsOf: stateURL)) }
                    catch { throw Failure.baseline }
                }
                var plan: [Transfer] = []
                guard let root = roots[remote] else { throw Failure.changed }
                try scan(local, remote: remote, relative: "", stamps: stamps, plan: &plan,
                         generation: generation, singleFile: root.dir ? nil : root)
                scanning = false
                plannedFiles = Int64(plan.count)
                if !plan.isEmpty {
                    reporting = true
                    try progress("syncing", current: plan[0].path, force: true, generation: generation)
                    try apply(plan, stamps: &stamps, stateURL: stateURL, generation: generation)
                }
                guard progressFiles == plannedFiles, progressDone == plannedBytes else { throw Failure.changed }
                if dirtyStamps > 0 { try save(stamps, to: stateURL); dirtyStamps = 0 }
                try progress("complete", current: "", force: true, generation: generation)
                completedRoots.insert(remoteID)
            } catch {
                completedRoots.remove(remoteID)
                reporting = true
                if dirtyStamps > 0 { try? save(stamps, to: stateURL) }
                if error is URLError { throw error }
                try check(generation)
                try? progress("error", force: true, generation: generation)
                if firstFailure == nil { firstFailure = error }
            }
        }
        if let firstFailure { throw firstFailure }
    }

    private func rejectLink(_ url: URL) throws {
        if (try? fm.destinationOfSymbolicLink(atPath: url.path)) != nil { throw Failure.unsafeLink }
        if fm.fileExists(atPath: url.path),
           try url.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink == true { throw Failure.unsafeLink }
    }

    private func save(_ stamps: [String: Stamp], to url: URL) throws {
        do { try JSONEncoder().encode(stamps).write(to: url, options: .atomic) }
        catch { throw Failure.baseline }
    }

    private func hash(_ url: URL) throws -> String {
        try rejectLink(url)
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        var digest = SHA256()
        while let bytes = try file.read(upToCount: 131_072), !bytes.isEmpty {
            guard let generation = current() else { throw Failure.stopped }
            if ProcessInfo.processInfo.systemUptime - lastProgress > 3 && reporting {
                try progress(scanning ? "scanning" : "syncing", generation: generation)
            }
            digest.update(data: bytes)
        }
        return digest.finalize().map { String(format: "%02x", $0) }.joined()
    }

    // Plan only changed files. Directory enumeration and hashing run once per cycle.
    private func scan(_ local: URL, remote: String, relative: String,
                      stamps: [String: Stamp], plan: inout [Transfer], generation: UInt64,
                      singleFile: Entry? = nil) throws {
        try check(generation)
        let remoteItems: [String: Entry]
        let localItems: [URL]
        if let singleFile {
            // Never enumerate a single-file grant's siblings, including local conflict copies.
            let only = local.appendingPathComponent(remote)
            try rejectLink(only)
            remoteItems = [remote: singleFile]
            localItems = fm.fileExists(atPath: only.path) ? [only] : []
        } else {
            remoteItems = try list(remote, generation: generation)
            localItems = try fm.contentsOfDirectory(at: local, includingPropertiesForKeys: [.isDirectoryKey, .isSymbolicLinkKey])
        }
        var locals: [String: (URL, Bool)] = [:]
        for url in localItems where validName(url.lastPathComponent, top: singleFile != nil) {
            let props = try url.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey])
            if props.isSymbolicLink == true { throw Failure.unsafeLink }
            locals[url.lastPathComponent] = (url, props.isDirectory == true)
        }
        for name in Set(locals.keys).union(remoteItems.keys).sorted() {
            try check(generation)
            let path = relative.isEmpty ? name : relative + "/" + name
            let remotePath = singleFile == nil ? remote + "/" + name : remote
            let url = local.appendingPathComponent(name)
            try rejectLink(url)
            let item = remoteItems[name]
            let own = locals[name]
            if item?.dir == true || own?.1 == true {
                guard !(item != nil && item?.dir == false), !(own != nil && own?.1 == false) else { throw Failure.typeConflict }
                if item == nil || own == nil {
                    if !reporting { reporting = true; try progress("scanning", current: path, force: true, generation: generation) }
                }
                if item == nil {
                    _ = try request(["op": "mkdir", "path": remotePath], generation: generation)
                }
                if own == nil { try fm.createDirectory(at: url, withIntermediateDirectories: false) }
                try scan(url, remote: remotePath, relative: path, stamps: stamps, plan: &plan, generation: generation)
                continue
            }
            if let item, !item.writable { continue }
            try progress("scanning", current: path, generation: generation)
            let localHash = try own.map { try self.localHash($0.0) }
            let old = stamps[path]
            if let item, let localHash, old?.hash == localHash && old?.version == item.version { continue }
            if !reporting { reporting = true; try progress("scanning", current: path, force: true, generation: generation) }
            let size: Int64
            if let item, localHash == nil || old?.version != item.version {
                size = item.size
            } else {
                guard let length = try url.resourceValues(forKeys: [.fileSizeKey]).fileSize else { throw Failure.changed }
                size = Int64(length)
            }
            guard size >= 0, size <= 9_007_199_254_740_991 - plannedBytes else { throw Failure.invalid }
            plannedBytes += size
            plan.append(Transfer(local: local, path: path, remotePath: remotePath, url: url, item: item, localHash: localHash))
        }
    }

    private func apply(_ plan: [Transfer], stamps: inout [String: Stamp], stateURL: URL, generation: UInt64) throws {
        for transfer in plan {
            try check(generation)
            let local = transfer.local, path = transfer.path, remotePath = transfer.remotePath
            let url = transfer.url, item = transfer.item, localHash = transfer.localHash
            try rejectLink(local)
            try rejectLink(url)
            try progress("syncing", current: path, generation: generation)
            let stamp = stamps[path]
            if let item, let localHash {
                let localChanged = stamp?.hash != localHash
                let remoteChanged = stamp?.version != item.version
                if !localChanged && !remoteChanged { continue }
                var synchronizedHash = localHash
                if localChanged && remoteChanged {
                    // Stage the remote bytes first. If a previous attempt already
                    // installed them, refresh the baseline without another conflict copy.
                    let staged = local.appendingPathComponent(".usb-stage-" + UUID().uuidString)
                    defer { try? fm.removeItem(at: staged) }
                    let remoteHash = try download(remotePath, to: staged, entry: item, expectedHash: nil, generation: generation)
                    synchronizedHash = remoteHash
                    if remoteHash != localHash {
                        let ext = url.pathExtension
                        let base = url.deletingPathExtension().lastPathComponent
                        let suffix = String(localHash.prefix(16))
                        let conflict = local.appendingPathComponent(base + " (conflict " + suffix + ")" + (ext.isEmpty ? "" : "." + ext))
                        try rejectLink(conflict)
                        if fm.fileExists(atPath: conflict.path) {
                            guard try hash(conflict) == localHash else { throw Failure.changed }
                        } else {
                            try fm.copyItem(at: url, to: conflict)
                        }
                        guard try hash(conflict) == localHash, try hash(url) == localHash else { throw Failure.changed }
                        _ = try fm.replaceItemAt(url, withItemAt: staged)
                    }
                } else if localChanged {
                    let version = try upload(url, to: remotePath, version: item.version, expectedHash: localHash, generation: generation)
                    stamps[path] = Stamp(hash: localHash, version: version)
                    try saveChanged(stamps, to: stateURL)
                    try fileFinished(generation: generation)
                    continue
                } else {
                    synchronizedHash = try download(remotePath, to: url, entry: item, expectedHash: localHash, generation: generation)
                }
                stamps[path] = Stamp(hash: synchronizedHash, version: item.version)
                try saveChanged(stamps, to: stateURL)
                try fileFinished(generation: generation)
            } else if let item {
                // A missing local file may be a deletion. Restore it.
                let receivedHash = try download(remotePath, to: url, entry: item, expectedHash: nil, generation: generation)
                stamps[path] = Stamp(hash: receivedHash, version: item.version)
                try saveChanged(stamps, to: stateURL)
                try fileFinished(generation: generation)
            } else if let localHash {
                let version = try upload(url, to: remotePath, version: "", expectedHash: localHash, generation: generation)
                stamps[path] = Stamp(hash: localHash, version: version)
                try saveChanged(stamps, to: stateURL)
                try fileFinished(generation: generation)
            }
        }
    }

    @discardableResult
    private func download(_ path: String, to url: URL, entry: Entry, expectedHash: String?, generation: UInt64) throws -> String {
        if !reporting { reporting = true; try progress("syncing", force: true, generation: generation) }
        try rejectLink(url)
        guard entry.size >= 0 else { throw Failure.invalid }
        let temp = url.deletingLastPathComponent().appendingPathComponent(".usb-" + UUID().uuidString)
        guard fm.createFile(atPath: temp.path, contents: nil) else { throw Failure.invalid }
        defer { try? fm.removeItem(at: temp) }
        let file = try FileHandle(forWritingTo: temp)
        defer { try? file.close() }
        var offset: Int64 = 0
        var received = SHA256()
        while offset < entry.size {
            let (_, bytes) = try request(["op": "read", "path": path, "offset": offset, "version": entry.version, "length": 1048576], generation: generation)
            guard !bytes.isEmpty, bytes.count <= 1_048_576, Int64(bytes.count) <= entry.size - offset else { throw Failure.invalid }
            try file.write(contentsOf: bytes)
            received.update(data: bytes)
            offset += Int64(bytes.count)
            progressDone += Int64(bytes.count)
            try progress("syncing", generation: generation)
        }
        try file.synchronize()
        let receivedHash = received.finalize().map { String(format: "%02x", $0) }.joined()
        // Verify the synchronized staging file before installing it atomically.
        guard try hash(temp) == receivedHash else { throw Failure.changed }
        try check(generation)
        try rejectLink(url)
        if fm.fileExists(atPath: url.path) {
            guard let expectedHash, try hash(url) == expectedHash else { throw Failure.changed }
            _ = try fm.replaceItemAt(url, withItemAt: temp)
        } else {
            guard expectedHash == nil else { throw Failure.changed }
            try fm.moveItem(at: temp, to: url)
        }
        return receivedHash
    }

    private func upload(_ url: URL, to path: String, version: String, expectedHash: String, generation: UInt64) throws -> String {
        if !reporting { reporting = true; try progress("syncing", force: true, generation: generation) }
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let size = Int64(try url.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0)
        var offset: Int64 = 0
        var sent = SHA256()
        repeat {
            try check(generation)
            let chunk = try file.read(upToCount: link?.uploadChunk ?? 131_072) ?? Data()
            let final = offset + Int64(chunk.count) == size
            guard offset + Int64(chunk.count) <= size, !chunk.isEmpty || final else { throw Failure.changed }
            sent.update(data: chunk)
            if final {
                let digest = sent.finalize().map { String(format: "%02x", $0) }.joined()
                guard digest == expectedHash, try localHash(url) == expectedHash else { throw Failure.changed }
            }
            let (reply, _) = try request(["op": "write", "path": path, "offset": offset,
                                          "version": version, "total": size, "final": final], data: chunk, generation: generation)
            offset += Int64(chunk.count)
            progressDone += Int64(chunk.count)
            try progress("syncing", generation: generation)
            if final {
                guard let next = reply["version"] as? String else { throw Failure.invalid }
                return next
            }
        } while offset <= size
        throw Failure.invalid
    }
}
