import Foundation
import FileProvider
import CryptoKit
import Darwin

enum USBFiles {
    private static var refreshTimer: DispatchSourceTimer?
    static func setRefreshing(_ active: Bool) {
        DispatchQueue.main.async {
            refreshTimer?.cancel()
            refreshTimer = nil
            guard active else { return }
            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now(), repeating: .seconds(3), leeway: .seconds(1))
            timer.setEventHandler {
                guard let id = UserDefaults.standard.string(forKey: "USBFileDomain"),
                      let manager = NSFileProviderManager(for: NSFileProviderDomain(identifier: NSFileProviderDomainIdentifier(rawValue: id), displayName: "TetherXDR · PC")) else { return }
                manager.signalEnumerator(for: .rootContainer) { _ in }
                manager.signalEnumerator(for: .workingSet) { _ in }
            }
            refreshTimer = timer
            timer.resume()
        }
    }
    static func code(_ id: String) -> String {
        SHA256.hash(data: Data(id.utf8)).prefix(8).map { String(format: "%02X", $0) }.joined()
    }
    static var token: String? { UserDefaults.standard.string(forKey: "USBFileDomain").map(code) }
    // Reuse the domain identifier so the pairing code remains unchanged.
    static func resetLocation(completion: @escaping (Error?) -> Void) {
        setEnabled(false) { error in
            if let error { completion(error); return }
            setEnabled(true, completion: completion)
        }
    }
    static func registered(completion: @escaping (String?, Error?) -> Void) {
        NSFileProviderManager.getDomainsWithCompletionHandler { domains, error in
            let id = domains.first { $0.identifier.rawValue.hasPrefix("txdr-") }?.identifier.rawValue
            DispatchQueue.main.async {
                if error == nil {
                    if let id {
                        UserDefaults.standard.set(id, forKey: "USBFileDomain")
                        UserDefaults.standard.set(id, forKey: "USBLastDomain")
                    }
                    else {
                        if let previous = UserDefaults.standard.string(forKey: "USBFileDomain") {
                            UserDefaults.standard.set(previous, forKey: "USBLastDomain")
                        }
                        UserDefaults.standard.removeObject(forKey: "USBFileDomain")
                    }
                }
                completion(id, error)
            }
        }
    }
    static func setEnabled(_ enabled: Bool, completion: @escaping (Error?) -> Void) {
        NSFileProviderManager.getDomainsWithCompletionHandler { domains, error in
            if let error { DispatchQueue.main.async { completion(error) }; return }
            let existing = domains.first { $0.identifier.rawValue.hasPrefix("txdr-") }
            let finish: (Error?) -> Void = { issue in
                registered { _, refreshError in completion(issue ?? refreshError) }
            }
            if enabled {
                if existing != nil { finish(nil); return }
                let identifier = UserDefaults.standard.string(forKey: "USBLastDomain") ?? ("txdr-" + UUID().uuidString)
                let domain = NSFileProviderDomain(identifier: NSFileProviderDomainIdentifier(rawValue: identifier),
                                                  displayName: "TetherXDR · PC")
                NSFileProviderManager.add(domain, completionHandler: finish)
            } else if let existing {
                guard let manager = NSFileProviderManager(for: existing) else {
                    finish(URLError(.resourceUnavailable))
                    return
                }
                // iPadOS has no preserve-data removal mode. Never unregister after a
                // failed or timed-out drain, including a late callback after timeout.
                DispatchQueue.main.async {
                    var pending = true
                    DispatchQueue.main.asyncAfter(deadline: .now() + 15) {
                        guard pending else { return }
                        pending = false
                        finish(URLError(.timedOut))
                    }
                    manager.waitForChanges(below: .rootContainer) { error in
                        DispatchQueue.main.async {
                            guard pending else { return }
                            pending = false
                            if let error { finish(error); return }
                            NSFileProviderManager.remove(existing, completionHandler: finish)
                        }
                    }
                }
            } else {
                finish(nil)
            }
        }
    }
}

// Apple USB multiplexing forwards to loopback. No Wi-Fi or LAN listener.
final class USBFileLink: @unchecked Sendable {
    private let port: UInt16
    private let key: SymmetricKey
    private let lock = NSLock()
    private var socketFD: Int32 = -1
    private let stateLock = NSLock()
    private var interruptFD: Int32 = -1
    private var cancelled = false
    private var advertisedChunk = 131_072
    private var needsDeviceInfo = false
    private static var deviceModel: String {
        var size = 0
        guard sysctlbyname("hw.machine", nil, &size, nil, 0) == 0, size > 0 else { return "iPad" }
        var bytes = [CChar](repeating: 0, count: size)
        guard sysctlbyname("hw.machine", &bytes, &size, nil, 0) == 0 else { return "iPad" }
        return String(cString: bytes)
    }
    var uploadChunk: Int {
        stateLock.lock(); defer { stateLock.unlock() }
        return advertisedChunk
    }
    init(port: UInt16, token: String) {
        self.port = port
        key = SymmetricKey(data: Data(token.utf8))
    }
    deinit { closeConnection() }
    private func closeConnection() {
        stateLock.lock(); defer { stateLock.unlock() }
        if socketFD >= 0 { interruptFD = -1; Darwin.close(socketFD); socketFD = -1 }
    }
    func cancel() {
        stateLock.lock()
        cancelled = true
        if interruptFD >= 0 { Darwin.shutdown(interruptFD, SHUT_RDWR) }
        stateLock.unlock()
    }
    func disconnect() {
        cancel()
        lock.lock(); defer { lock.unlock() }
        closeConnection()
    }
    private func read(_ n: Int) throws -> Data {
        guard n >= 0 && n <= 8 * 1024 * 1024 else { throw CocoaError(.fileReadCorruptFile) }
        var data = Data(count: n)
        try data.withUnsafeMutableBytes { (buffer: UnsafeMutableRawBufferPointer) in
            var off = 0
            while off < n {
                let count = Darwin.recv(socketFD, buffer.baseAddress!.advanced(by: off), n - off, 0)
                guard count > 0 else { throw URLError(.networkConnectionLost) }
                off += count
            }
        }
        return data
    }
    private func send(_ data: Data) throws {
        try data.withUnsafeBytes { (buffer: UnsafeRawBufferPointer) in
            var off = 0
            while off < buffer.count {
                let count = Darwin.send(socketFD, buffer.baseAddress!.advanced(by: off), buffer.count - off, 0)
                guard count > 0 else { throw URLError(.networkConnectionLost) }
                off += count
            }
        }
    }
    private func connect() throws {
        let listener = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard listener >= 0 else { throw URLError(.cannotConnectToHost) }
        defer { Darwin.close(listener) }
        let intSize = socklen_t(MemoryLayout<Int32>.size)
        var one: Int32 = 1
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, intSize)
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_port = port.bigEndian
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(listener, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bound == 0, Darwin.listen(listener, 1) == 0 else { throw URLError(.cannotConnectToHost) }
        var p = pollfd(fd: listener, events: Int16(POLLIN), revents: 0)
        var ready = false
        for _ in 0..<60 {
            stateLock.lock(); let stopped = cancelled; stateLock.unlock()
            if stopped { throw URLError(.cancelled) }
            let result = Darwin.poll(&p, 1, 100)
            if result > 0 { ready = true; break }
            if result < 0 && errno != EINTR { throw URLError(.cannotConnectToHost) }
        }
        guard ready else { throw URLError(.timedOut) }
        socketFD = Darwin.accept(listener, nil, nil)
        guard socketFD >= 0 else { throw URLError(.cannotConnectToHost) }
        stateLock.lock()
        interruptFD = socketFD
        let stopped = cancelled
        stateLock.unlock()
        guard !stopped else { throw URLError(.cancelled) }
        var timeout = timeval(tv_sec: 8, tv_usec: 0)
        for opt in [SO_SNDTIMEO, SO_RCVTIMEO] {
            setsockopt(socketFD, SOL_SOCKET, opt, &timeout, socklen_t(MemoryLayout<timeval>.size))
        }
        setsockopt(socketFD, SOL_SOCKET, SO_NOSIGPIPE, &one, intSize)
        setsockopt(socketFD, Int32(IPPROTO_TCP), TCP_NODELAY, &one, intSize)
        let host = try read(32)
        var rng = SystemRandomNumberGenerator()
        let pad = Data((0..<32).map { _ in UInt8.random(in: .min ... .max, using: &rng) })
        let clientProof = Data(HMAC<SHA256>.authenticationCode(for: Data([1]) + host + pad, using: key))
        try send(pad + clientProof)
        guard HMAC<SHA256>.isValidAuthenticationCode(try read(32), authenticating: Data([2]) + host + pad, using: key)
        else { throw URLError(.userAuthenticationRequired) }
        needsDeviceInfo = true
    }
    func request(_ body: [String: Any], data: Data = Data()) throws -> ([String: Any], Data) {
        lock.lock(); defer { lock.unlock() }
        stateLock.lock()
        let stopped = cancelled
        stateLock.unlock()
        guard !stopped else { throw URLError(.cancelled) }
        for attempt in 0...1 {
            do {
                if socketFD < 0 { try connect() }
                var request = body
                if needsDeviceInfo {
                    request["deviceModel"] = Self.deviceModel
                    let version = ProcessInfo.processInfo.operatingSystemVersion
                    request["deviceOS"] = "iPadOS \(version.majorVersion).\(version.minorVersion).\(version.patchVersion)"
                }
                request["bytes"] = data.count
                let header = try JSONSerialization.data(withJSONObject: request)
                guard header.count <= 65536, data.count <= 1048576 else { throw CocoaError(.fileWriteInvalidFileName) }
                var size = UInt32(header.count).bigEndian
                try send(withUnsafeBytes(of: &size) { Data($0) } + header)
                try send(data)
                let count = try read(4).reduce(0) { ($0 << 8) | Int($1) }
                guard let reply = try JSONSerialization.jsonObject(with: read(count)) as? [String: Any] else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                let payload = try read(reply["bytes"] as? Int ?? 0)
                needsDeviceInfo = false
                if let err = reply["error"] as? String {
                    switch err {
                    case "missing": throw CocoaError(.fileNoSuchFile)
                    case "conflict": throw CocoaError(.fileWriteFileExists)
                    case "readonly": throw CocoaError(.fileWriteNoPermission)
                    default: throw CocoaError(.fileReadUnknown)
                    }
                }
                if let next = reply["uploadChunk"] as? Int, (131_072...1_048_576).contains(next) {
                    stateLock.lock()
                    advertisedChunk = next
                    stateLock.unlock()
                }
                return (reply, payload)
            } catch {
                closeConnection()
                // A dropped sync connection invalidates the root snapshot. Re-list before
                // continuing so a revoked or replaced folder never inherits pending writes.
                if port == 27426 || attempt > 0 || (error as? URLError)?.code != .networkConnectionLost { throw error }
            }
        }
        throw URLError(.cannotConnectToHost)
    }
}
