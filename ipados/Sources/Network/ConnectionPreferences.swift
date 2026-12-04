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
    var wireless = false
    var viaRelay = false
    var address = ""
    var key = ""
    var profile = WirelessStreamProfile()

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
        prefs.viaRelay = d.bool(forKey: "TetherXDR.remote.relay")
        prefs.address = d.string(forKey: "TetherXDR.remote.address") ?? ""
        var result: CFTypeRef?
        var request = keychain
        request[kSecReturnData as String] = true
        if SecItemCopyMatching(request as CFDictionary, &result) == errSecSuccess, let bytes = result as? Data {
            prefs.key = String(decoding: bytes, as: UTF8.self)
        }
        prefs.profile.quality = min(3, max(0, d.object(forKey: "TetherXDR.remote.quality") as? Int ?? 1))
        let fps = d.integer(forKey: "TetherXDR.remote.fps")
        prefs.profile.fps = [30, 60, 90, 120].contains(fps) ? fps : 60
        prefs.profile.custom = d.bool(forKey: "TetherXDR.remote.custom")
        prefs.profile.customMbps = min(80, max(3, d.object(forKey: "TetherXDR.remote.mbps") as? Int ?? 10))
        return prefs
    }

    @discardableResult func save() -> Bool {
        if wireless {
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
        d.set(viaRelay, forKey: "TetherXDR.remote.relay")
        d.set(address, forKey: "TetherXDR.remote.address")
        d.set(profile.quality, forKey: "TetherXDR.remote.quality")
        d.set(profile.fps, forKey: "TetherXDR.remote.fps")
        d.set(profile.custom, forKey: "TetherXDR.remote.custom")
        d.set(profile.customMbps, forKey: "TetherXDR.remote.mbps")
        return true
    }
}
