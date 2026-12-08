import Foundation

struct WiredPortSettings: Equatable {
    var automatic = true
    var preferredPort: UInt16 = TxdrProtocol.defaultTcpPort

    static let preferenceKey = "TetherXDR.wiredPortSettings"

    static func load(from defaults: UserDefaults = .standard) -> Self {
        guard let values = defaults.dictionary(forKey: preferenceKey) else { return Self() }
        let raw = values["preferredPort"] as? Int ?? Int(TxdrProtocol.defaultTcpPort)
        let automatic = values["automatic"] as? Bool ?? true
        let valid = (1...65535).contains(raw) && (!automatic || raw != Int(TxdrProtocol.wiredPortRendezvousPort))
        return Self(automatic: automatic,
                    preferredPort: UInt16(clamping: valid ? raw : Int(TxdrProtocol.defaultTcpPort)))
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(["automatic": automatic, "preferredPort": Int(preferredPort)], forKey: Self.preferenceKey)
    }

    var candidates: [UInt16] {
        guard automatic else { return [preferredPort] }
        let preferred = preferredPort == TxdrProtocol.wiredPortRendezvousPort
            ? TxdrProtocol.defaultTcpPort : preferredPort
        return [preferred, TxdrProtocol.defaultTcpPort, 27015].reduce(into: []) { ports, port in
            if !ports.contains(port) { ports.append(port) }
        }
    }
}
