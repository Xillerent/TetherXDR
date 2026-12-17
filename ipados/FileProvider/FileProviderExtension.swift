import Foundation
import FileProvider
import UniformTypeIdentifiers
import CryptoKit

private typealias ID = NSFileProviderItemIdentifier
private let queue = DispatchQueue(label: "com.tetherxdr.files.io", qos: .utility)
private func fpError(_ code: NSFileProviderError.Code) -> NSError {
    NSError(domain: NSFileProviderErrorDomain, code: code.rawValue)
}
private func mapError(_ error: Error) -> Error {
    if let e = error as? URLError {
        return fpError(e.code == .userAuthenticationRequired ? .notAuthenticated : .serverUnreachable)
    }
    if let e = error as? CocoaError, e.code == .fileNoSuchFile { return fpError(.noSuchItem) }
    return error
}
private func identifier(_ path: String, _ index: RenameIndex) -> ID {
    path.isEmpty ? .rootContainer : ID(rawValue: Data(index.identity(for: path).utf8).base64EncodedString().replacingOccurrences(of: "/", with: "_"))
}
private func decode(_ id: ID, _ index: RenameIndex) throws -> String {
    if id == .rootContainer || id == .workingSet { return "" }
    guard let d = Data(base64Encoded: id.rawValue.replacingOccurrences(of: "_", with: "/")),
          let raw = String(data: d, encoding: .utf8), let path = index.path(for: raw), !path.isEmpty else { throw fpError(.noSuchItem) }
    return path
}
private func join(_ parent: String, _ name: String) throws -> String {
    guard !name.isEmpty, name != ".", name != "..", !name.contains("/"), !name.contains("\\") else {
        throw CocoaError(.fileWriteInvalidFileName)
    }
    return parent.isEmpty ? name : parent + "/" + name
}
private final class Entry: NSObject, NSFileProviderItem {
    let path: String
    let dir: Bool
    let write: Bool
    let length: Int64
    let version: String
    let wireVersion: String
    let timestamp: Double
    let itemIdentifier: ID
    let parentItemIdentifier: ID
    init(_ path: String, _ info: [String: Any], _ index: RenameIndex) {
        itemIdentifier = identifier(path, index)
        parentItemIdentifier = identifier(path.split(separator: "/").dropLast().joined(separator: "/"), index)
        self.path = path
        dir = info["dir"] as? Bool ?? true
        write = info["write"] as? Bool ?? false
        length = (info["size"] as? NSNumber)?.int64Value ?? 0
        let baseVersion = info["version"] as? String ?? "1"
        wireVersion = baseVersion
        version = info["rootID"].map { baseVersion + ":" + String(describing: $0) } ?? baseVersion
        timestamp = info["modified"] as? Double ?? 0
    }
    var filename: String { path.isEmpty ? "TetherXDR · PC" : (path as NSString).lastPathComponent }
    var contentType: UTType { dir ? .folder : UTType(filenameExtension: (filename as NSString).pathExtension) ?? .data }
    var documentSize: NSNumber? { dir ? nil : NSNumber(value: length) }
    var contentModificationDate: Date? { timestamp == 0 ? nil : Date(timeIntervalSince1970: timestamp) }
    var capabilities: NSFileProviderItemCapabilities {
        var result: NSFileProviderItemCapabilities = [.allowsReading]
        if dir { result.insert(.allowsContentEnumerating) }
        if write {
            result.insert(dir ? .allowsAddingSubItems : .allowsWriting)
            if path.contains("/") { result.insert(.allowsRenaming) }
        }
        return result
    }
    var revision: String { version + (write ? ":rw:" : ":ro:") + filename }
    var itemVersion: NSFileProviderItemVersion {
        let v = Data(version.utf8)
        return NSFileProviderItemVersion(contentVersion: v, metadataVersion: Data(revision.utf8))
    }
}
private final class Listing: NSObject, NSFileProviderEnumerator {
    private let queue = DispatchQueue(label: "com.tetherxdr.files.listing", qos: .utility)
    let link: USBFileLink
    let container: ID
    let index: RenameIndex
    private var previous = [ID: String]()
    private var anchor = NSFileProviderSyncAnchor(Data(UUID().uuidString.utf8))
    private let key: String
    private var timer: DispatchSourceTimer?
    init(_ index: RenameIndex, _ link: USBFileLink, key: String, container: ID, domain: NSFileProviderDomain) {
        self.container = container
        self.index = index
        self.link = link
        self.key = key
        super.init()
        if let state = UserDefaults.standard.dictionary(forKey: key),
           let saved = state["anchor"] as? Data, let values = state["versions"] as? [String: String] {
            anchor = NSFileProviderSyncAnchor(saved)
            previous = Dictionary(uniqueKeysWithValues: values.map { (ID(rawValue: $0.key), $0.value) })
        }
        if container != .workingSet,
           let manager = NSFileProviderManager(for: domain) {
            let timer = DispatchSource.makeTimerSource(queue: queue)
            timer.schedule(deadline: .now() + 3, repeating: 3, leeway: .seconds(1))
            timer.setEventHandler { manager.signalEnumerator(for: container) { _ in } }
            self.timer = timer
            timer.resume()
        }
    }
    deinit { timer?.cancel() }
    private func persist() {
        let values = Dictionary(uniqueKeysWithValues: previous.map { ($0.key.rawValue, $0.value) })
        UserDefaults.standard.set(["anchor":anchor.rawValue, "versions":values] as [String:Any], forKey: key)
    }
    func invalidate() { timer?.cancel(); timer = nil }
    private func entries() throws -> [Entry] {
        let path = try decode(container, index)
        let (reply, _) = try link.request(["op": "list", "path": path])
        guard let items = reply["items"] as? [[String: Any]] else { throw CocoaError(.fileReadCorruptFile) }
        return try items.map { Entry(try join(path, $0["name"] as? String ?? ""), $0, index) }
    }
    func enumerateItems(for observer: NSFileProviderEnumerationObserver, startingAt page: NSFileProviderPage) {
        queue.async {
            do {
                let entries = try self.entries()
                self.previous = Dictionary(entries.map { ($0.itemIdentifier, $0.revision) }, uniquingKeysWith: { _, b in b })
                self.persist()
                observer.didEnumerate(entries)
                observer.finishEnumerating(upTo: nil)
            } catch { observer.finishEnumeratingWithError(mapError(error)) }
        }
    }
    func currentSyncAnchor(completionHandler: @escaping (NSFileProviderSyncAnchor?) -> Void) {
        queue.async { completionHandler(self.anchor) }
    }
    func enumerateChanges(for observer: NSFileProviderChangeObserver, from syncAnchor: NSFileProviderSyncAnchor) {
        queue.async {
            guard syncAnchor == self.anchor else { observer.finishEnumeratingWithError(fpError(.syncAnchorExpired)); return }
            do {
                let all = try self.entries()
                let latest = Dictionary(all.map { ($0.itemIdentifier, $0.revision) }, uniquingKeysWith: { _, b in b })
                observer.didDeleteItems(withIdentifiers: self.previous.keys.filter { latest[$0] == nil })
                observer.didUpdate(all.filter { self.previous[$0.itemIdentifier] != $0.revision })
                self.previous = latest
                self.anchor = NSFileProviderSyncAnchor(Data(UUID().uuidString.utf8))
                self.persist()
                observer.finishEnumeratingChanges(upTo: self.anchor, moreComing: false)
            } catch { observer.finishEnumeratingWithError(mapError(error)) }
        }
    }
}

final class FileProviderExtension: NSObject, NSFileProviderReplicatedExtension {
    private let link: USBFileLink
    private let domain: NSFileProviderDomain
    private let index: RenameIndex
    required init(domain: NSFileProviderDomain) {
        self.domain = domain
        index = RenameIndex(domain.identifier.rawValue)
        link = USBFileLink(port: 27425, token: USBFiles.code(domain.identifier.rawValue))
        super.init()
    }
    func invalidate() { link.cancel(); queue.async { self.link.disconnect() } }
    func enumerator(for containerItemIdentifier: NSFileProviderItemIdentifier,
                    request: NSFileProviderRequest) throws -> NSFileProviderEnumerator {
        let token = domain.identifier.rawValue + "/" + containerItemIdentifier.rawValue
        let key = "listing." + Data(SHA256.hash(data: Data(token.utf8))).base64EncodedString()
        return Listing(index, link, key: key, container: containerItemIdentifier, domain: domain)
    }
    private func stat(_ path: String) throws -> Entry {
        if path.isEmpty { return Entry("", [:], index) }
        return Entry(path, try link.request(["op": "stat", "path": path]).0, index)
    }
    func item(for identifier: NSFileProviderItemIdentifier, request: NSFileProviderRequest,
              completionHandler: @escaping (NSFileProviderItem?, Error?) -> Void) -> Progress {
        let p = Progress(totalUnitCount: 1)
        queue.async {
            do { let entry = try self.stat(decode(identifier, self.index)); p.completedUnitCount = 1; completionHandler(entry, nil) }
            catch { completionHandler(nil, mapError(error)) }
        }
        return p
    }
    func fetchContents(for itemIdentifier: NSFileProviderItemIdentifier, version requestedVersion: NSFileProviderItemVersion?,
                       request: NSFileProviderRequest, completionHandler: @escaping (URL?, NSFileProviderItem?, Error?) -> Void) -> Progress {
        let p = Progress(totalUnitCount: 1)
        queue.async {
            var partial: URL?
            do {
                let item = try self.stat(decode(itemIdentifier, self.index))
                guard !item.dir, let manager = NSFileProviderManager(for: self.domain) else { throw fpError(.noSuchItem) }
                if let requestedVersion, requestedVersion.contentVersion != item.itemVersion.contentVersion { throw CocoaError(.fileReadUnknown) }
                let url = try manager.temporaryDirectoryURL().appendingPathComponent(UUID().uuidString)
                partial = url
                guard FileManager.default.createFile(atPath: url.path, contents: nil) else { throw CocoaError(.fileWriteUnknown) }
                let file = try FileHandle(forWritingTo: url)
                defer { try? file.close() }
                p.totalUnitCount = max(1, item.length)
                var offset: Int64 = 0
                while offset < item.length {
                    if p.isCancelled { throw CocoaError(.userCancelled) }
                    let (_, chunk) = try self.link.request(["op":"read", "path":item.path, "offset":offset, "version":item.wireVersion, "length":1048576])
                    guard !chunk.isEmpty, offset + Int64(chunk.count) <= item.length else { throw CocoaError(.fileReadCorruptFile) }
                    try file.write(contentsOf: chunk)
                    offset += Int64(chunk.count)
                    p.completedUnitCount = offset
                }
                try file.synchronize()
                try file.close()
                p.completedUnitCount = p.totalUnitCount
                completionHandler(url, item, nil)
            } catch {
                if let partial { try? FileManager.default.removeItem(at: partial) }
                completionHandler(nil, nil, mapError(error))
            }
        }
        return p
    }
    private func upload(_ path: String, _ source: URL?, _ version: String, _ p: Progress) throws -> Entry {
        let file = try source.map { try FileHandle(forReadingFrom: $0) }
        defer { try? file?.close() }
        let total = Int64(try file?.seekToEnd() ?? 0)
        try file?.seek(toOffset: 0)
        p.totalUnitCount = max(1, total)
        var offset: Int64 = 0
        repeat {
            if p.isCancelled { throw CocoaError(.userCancelled) }
            let chunk = try file?.read(upToCount: link.uploadChunk) ?? Data()
            let next = offset + Int64(chunk.count)
            guard next <= total, next > offset || total == 0 else { throw CocoaError(.fileReadCorruptFile) }
            _ = try link.request(["op":"write","path":path,"offset":offset,"total":total,"version":version,"final":next == total], data: chunk)
            offset = next
            p.completedUnitCount = offset
        } while offset < total
        p.completedUnitCount = p.totalUnitCount
        return try stat(path)
    }
    func createItem(basedOn itemTemplate: NSFileProviderItem, fields: NSFileProviderItemFields, contents url: URL?,
                    options: NSFileProviderCreateItemOptions, request: NSFileProviderRequest,
                    completionHandler: @escaping (NSFileProviderItem?, NSFileProviderItemFields, Bool, Error?) -> Void) -> Progress {
        let p = Progress(totalUnitCount: 1)
        queue.async {
            do {
                let path = try join(decode(itemTemplate.parentItemIdentifier, self.index), itemTemplate.filename)
                let item: Entry
                if itemTemplate.contentType?.conforms(to: .folder) == true {
                    _ = try self.link.request(["op":"mkdir","path":path])
                    item = try self.stat(path)
                } else { item = try self.upload(path, url, "", p) }
                p.completedUnitCount = p.totalUnitCount
                completionHandler(item, [], false, nil)
            } catch { completionHandler(nil, [], false, mapError(error)) }
        }
        return p
    }
    func modifyItem(_ item: NSFileProviderItem, baseVersion version: NSFileProviderItemVersion,
                    changedFields: NSFileProviderItemFields, contents newContents: URL?, options: NSFileProviderModifyItemOptions,
                    request: NSFileProviderRequest, completionHandler: @escaping (NSFileProviderItem?, NSFileProviderItemFields, Bool, Error?) -> Void) -> Progress {
        let p = Progress(totalUnitCount: 1)
        queue.async {
            do {
                let path = try decode(item.itemIdentifier, self.index)
                let initial = try self.stat(path)
                guard !changedFields.contains(.parentItemIdentifier) || item.parentItemIdentifier == initial.parentItemIdentifier
                else { throw CocoaError(.fileWriteNoPermission) }
                var result = initial
                if changedFields.contains(.filename) || changedFields.contains(.contents) {
                    guard initial.write else { throw CocoaError(.fileWriteNoPermission) }
                    guard version.contentVersion == initial.itemVersion.contentVersion else { throw CocoaError(.fileWriteFileExists) }
                }
                if changedFields.contains(.filename), item.filename != initial.filename {
                    guard let slash = path.lastIndex(of: "/") else { throw CocoaError(.fileWriteNoPermission) }
                    let destination = try join(String(path[..<slash]), item.filename)
                    let (info, _) = try self.link.request(["op": "rename", "path": path,
                                                          "name": item.filename, "version": initial.wireVersion])
                    self.index.renamed(path, to: destination)
                    result = Entry(destination, info, self.index)
                }
                if changedFields.contains(.contents) {
                    guard let newContents, !result.dir else { throw CocoaError(.fileReadCorruptFile) }
                    result = try self.upload(result.path, newContents, result.wireVersion, p)
                }
                p.completedUnitCount = p.totalUnitCount
                completionHandler(result, [], false, nil)
            } catch { completionHandler(nil, [], false, mapError(error)) }
        }
        return p
    }
    func deleteItem(identifier: NSFileProviderItemIdentifier, baseVersion version: NSFileProviderItemVersion,
                    options: NSFileProviderDeleteItemOptions, request: NSFileProviderRequest,
                    completionHandler: @escaping (Error?) -> Void) -> Progress {
        completionHandler(CocoaError(.fileWriteNoPermission))
        return Progress(totalUnitCount: 0)
    }
}
