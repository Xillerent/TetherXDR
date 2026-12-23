import Foundation
import Security

struct WirelessStreamProfile: Equatable {
    var quality = 1
    var fps = 60
    var custom = false
    var customMbps = 10

    var bitrate: Int {
        if custom { return customMbps }
        let at60 = [5, 10, 20, 27][min(3, max(0, quality))]
        return max(3, (at60 * fps + 30) / 60)
    }

    // Native dimensions are supplied by the active device/session in landscape order.
    func encode(nativeWidth: UInt16, nativeHeight: UInt16) -> Data {
        var payload = Data(capacity: 8)
        let dimensions: (UInt16, UInt16)
        switch quality {
        case 0, 1: dimensions = (1920, 1080)
        case 2: dimensions = (2560, 1440)
        default: dimensions = (nativeWidth, nativeHeight)
        }
        payload.appendLE(dimensions.0)
        payload.appendLE(dimensions.1)
        payload.appendLE(UInt16(fps))
        payload.appendLE(UInt16(bitrate))
        return payload
    }
}

struct WirelessDestination: Equatable {
    let host: String
    let port: UInt16
    let viaRelay: Bool
    let key: String
}

struct WirelessPairingDetails {
    let key: String
    let directAddress: String
    let relayAddress: String

    init?(payload: Data) {
        guard payload.count == 340 else { return nil }
        key = String(decoding: payload.prefix(64), as: UTF8.self)
        guard WirelessCrypto.isPairingKey(key) else { return nil }
        directAddress = String(decoding: payload.dropFirst(64).prefix(16).prefix { $0 != 0 }, as: UTF8.self)
        relayAddress = String(decoding: payload.dropFirst(80).prefix { $0 != 0 }, as: UTF8.self)
    }
}

struct ConnectionPreferences {
    static let webRTCBitrateRange = 1...200
    static let wirelessBitrateRange = 3...200
    private struct TurnCredentials: Codable {
        var username: String
        var password: String
    }
    var wireless = false
    var webRTC = false
    var viaRelay = false
    var address = ""
    var key = ""
    var signalingURL = ""
    var stunURL = "stun:stun.l.google.com:19302"
    var turnURL = ""
    var turnUsername = ""
    var turnPassword = ""
    var forceTurn = false
    var profile = WirelessStreamProfile()
    var webRTCQualityWidth = 0
    var webRTCQualityHeight = 0
    var webRTCQualityFps = 0
    var webRTCColorQuality = 0
    var webRTCCustomBitrate = false
    var webRTCBitrateMbps = 8

    var isTailscaleAddress: Bool {
        guard !viaRelay, let host = destination?.host else { return false }
        let octets = host.split(separator: ".", omittingEmptySubsequences: false).compactMap { UInt8($0) }
        return octets.count == 4 && octets[0] == 100 && (64...127).contains(octets[1])
    }

    var destination: WirelessDestination? {
        guard wireless, WirelessCrypto.isPairingKey(key) else { return nil }
        let address = address.trimmingCharacters(in: .whitespacesAndNewlines)
        let parts = address.split(separator: ":", omittingEmptySubsequences: false)
        let hostChars = CharacterSet(charactersIn: "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")
        guard (1...2).contains(parts.count), let name = parts.first, !name.isEmpty, name.count <= 253,
              name.unicodeScalars.allSatisfy(hostChars.contains) else { return nil }
        let port: UInt16
        if parts.count == 2 {
            guard let supplied = UInt16(parts[1]), supplied > 0 else { return nil }
            port = supplied
        } else {
            port = viaRelay ? TxdrProtocol.relayTcpPort : TxdrProtocol.wirelessTcpPort
        }
        return WirelessDestination(host: String(name), port: port, viaRelay: viaRelay, key: key.lowercased())
    }

    private static let keychain: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword,
        kSecAttrService as String: "com.tetherxdr.wireless",
        kSecAttrAccount as String: "pairing"
    ]

    static func load() -> Self {
        let d = UserDefaults.standard
        var prefs = Self()
        prefs.wireless = d.bool(forKey: "TetherXDR.remote.enabled")
        prefs.webRTC = d.bool(forKey: "TetherXDR.remote.webRTC")
        prefs.viaRelay = d.bool(forKey: "TetherXDR.remote.relay")
        prefs.address = d.string(forKey: "TetherXDR.remote.address") ?? ""
        prefs.signalingURL = d.string(forKey: "TetherXDR.remote.signalingURL") ?? prefs.signalingURL
        prefs.stunURL = d.string(forKey: "TetherXDR.remote.stunURL") ?? prefs.stunURL
        prefs.turnURL = d.string(forKey: "TetherXDR.remote.turnURL") ?? ""
        var turnQuery = keychain
        turnQuery[kSecAttrAccount as String] = "turn-credentials"
        turnQuery[kSecReturnData as String] = true
        var turnResult: CFTypeRef?
        if SecItemCopyMatching(turnQuery as CFDictionary, &turnResult) == errSecSuccess,
           let bytes = turnResult as? Data,
           let credentials = try? JSONDecoder().decode(TurnCredentials.self, from: bytes) {
            prefs.turnUsername = credentials.username
            prefs.turnPassword = credentials.password
        }
        prefs.forceTurn = d.bool(forKey: "TetherXDR.remote.forceTurn")
        var result: CFTypeRef?
        var request = keychain
        request[kSecReturnData as String] = true
        if SecItemCopyMatching(request as CFDictionary, &result) == errSecSuccess, let bytes = result as? Data {
            prefs.key = String(decoding: bytes, as: UTF8.self)
        }
        prefs.webRTCQualityWidth = [-1, 0, 960, 1280, 1920].contains(d.integer(forKey: "TetherXDR.remote.webRTCQualityWidth")) ? d.integer(forKey: "TetherXDR.remote.webRTCQualityWidth") : 0
        prefs.webRTCQualityHeight = [-1, 0, 540, 720, 1080].contains(d.integer(forKey: "TetherXDR.remote.webRTCQualityHeight")) ? d.integer(forKey: "TetherXDR.remote.webRTCQualityHeight") : 0
        let webRTCFps = d.integer(forKey: "TetherXDR.remote.webRTCQualityFps")
        prefs.webRTCQualityFps = [0, 30, 60, 90, 120].contains(webRTCFps) ? webRTCFps : 0
        prefs.webRTCCustomBitrate = d.bool(forKey: "TetherXDR.remote.webRTCCustomBitrate")
        if let mbps = d.object(forKey: "TetherXDR.remote.webRTCBitrateMbps") as? Int,
           Self.webRTCBitrateRange.contains(mbps) {
            prefs.webRTCBitrateMbps = mbps
        }
        let webRTCColorQuality = d.integer(forKey: "TetherXDR.remote.webRTCColorQuality")
        prefs.webRTCColorQuality = [0, 1, 2].contains(webRTCColorQuality) ? webRTCColorQuality : 0
        prefs.profile.quality = min(3, max(0, d.object(forKey: "TetherXDR.remote.quality") as? Int ?? 1))
        let fps = d.integer(forKey: "TetherXDR.remote.fps")
        prefs.profile.fps = [30, 60, 90, 120].contains(fps) ? fps : 60
        prefs.profile.custom = d.bool(forKey: "TetherXDR.remote.custom")
        prefs.profile.customMbps = min(Self.wirelessBitrateRange.upperBound, max(Self.wirelessBitrateRange.lowerBound, d.object(forKey: "TetherXDR.remote.mbps") as? Int ?? 10))
        return prefs
    }

    @discardableResult func save() -> Bool {
        if wireless || webRTC {
            let data = Data(key.utf8)
            let fields = [kSecValueData as String: data]
            var status = SecItemUpdate(Self.keychain as CFDictionary, fields as CFDictionary)
            if status == errSecItemNotFound {
                var request = Self.keychain
                request[kSecValueData as String] = data
                request[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
                status = SecItemAdd(request as CFDictionary, nil)
            }
            guard status == errSecSuccess else { return false }
        }
        let d = UserDefaults.standard
        d.set(wireless, forKey: "TetherXDR.remote.enabled")
        d.set(webRTC, forKey: "TetherXDR.remote.webRTC")
        d.set(viaRelay, forKey: "TetherXDR.remote.relay")
        d.set(address, forKey: "TetherXDR.remote.address")
        d.set(signalingURL, forKey: "TetherXDR.remote.signalingURL")
        d.set(stunURL, forKey: "TetherXDR.remote.stunURL")
        d.set(turnURL, forKey: "TetherXDR.remote.turnURL")
        d.set(forceTurn, forKey: "TetherXDR.remote.forceTurn")
        d.set(webRTCQualityWidth, forKey: "TetherXDR.remote.webRTCQualityWidth")
        d.set(webRTCQualityHeight, forKey: "TetherXDR.remote.webRTCQualityHeight")
        d.set(webRTCQualityFps, forKey: "TetherXDR.remote.webRTCQualityFps")
        d.set(webRTCCustomBitrate, forKey: "TetherXDR.remote.webRTCCustomBitrate")
        d.set(webRTCBitrateMbps, forKey: "TetherXDR.remote.webRTCBitrateMbps")
        d.set(webRTCColorQuality, forKey: "TetherXDR.remote.webRTCColorQuality")
        d.set(profile.quality, forKey: "TetherXDR.remote.quality")
        d.set(profile.fps, forKey: "TetherXDR.remote.fps")
        d.set(profile.custom, forKey: "TetherXDR.remote.custom")
        d.set(profile.customMbps, forKey: "TetherXDR.remote.mbps")
        var turnQuery = Self.keychain
        turnQuery[kSecAttrAccount as String] = "turn-credentials"
        if turnURL.isEmpty && turnUsername.isEmpty && turnPassword.isEmpty {
            SecItemDelete(turnQuery as CFDictionary)
        } else if let bytes = try? JSONEncoder().encode(TurnCredentials(username: turnUsername, password: turnPassword)) {
            let fields = [kSecValueData as String: bytes]
            var status = SecItemUpdate(turnQuery as CFDictionary, fields as CFDictionary)
            if status == errSecItemNotFound {
                var add = turnQuery
                add[kSecValueData as String] = bytes
                add[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
                status = SecItemAdd(add as CFDictionary, nil)
            }
            guard status == errSecSuccess else { return false }
        }
        return true
    }
}
