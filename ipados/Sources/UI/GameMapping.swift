import Foundation

/// Independent game profile. It never overwrites the normal virtual keyboard layout.
struct GameMappingLayout: Codable, Equatable {
    static let storageKey = "TetherXDR.gameMapping.layout"
    var controls: [GameMappingControl]
    var buttonOpacity: Double
    /// Up, left, down, right HID usages.
    var movementUsages: [UInt8] = [0x1A, 0x1D, 0x16, 0x07]
    static let defaults = GameMappingLayout(controls: GameMappingControl.defaults, buttonOpacity: 0.72)

    private enum CodingKeys: String, CodingKey { case controls, buttonOpacity, movementUsages }

    init(controls: [GameMappingControl], buttonOpacity: Double, movementUsages: [UInt8] = [0x1A, 0x1D, 0x16, 0x07]) {
        self.controls = controls
        self.buttonOpacity = buttonOpacity
        self.movementUsages = movementUsages
    }

    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        controls = try values.decode([GameMappingControl].self, forKey: .controls)
        buttonOpacity = try values.decodeIfPresent(Double.self, forKey: .buttonOpacity) ?? 0.72
        movementUsages = try values.decodeIfPresent([UInt8].self, forKey: .movementUsages) ?? [0x1A, 0x1D, 0x16, 0x07]
    }

    static func load(from store: UserDefaults = .standard) -> Self {
        guard let data = store.data(forKey: storageKey), let layout = try? JSONDecoder().decode(Self.self, from: data) else { return .defaults }
        return layout.sanitized
    }

    func save(to store: UserDefaults = .standard) {
        guard let data = try? JSONEncoder().encode(sanitized) else { return }
        store.set(data, forKey: Self.storageKey)
    }

    var sanitized: Self {
        var copy = self
        copy.buttonOpacity = min(1, max(0.1, buttonOpacity.isFinite ? buttonOpacity : 0.72))
        if movementUsages.count != 4 || !movementUsages.allSatisfy({ VirtualKeyboardKey.supportedUsages.contains($0) }) {
            copy.movementUsages = [0x1A, 0x1D, 0x16, 0x07]
        }
        copy.controls = controls.filter { $0.x.isFinite && $0.y.isFinite && $0.size.isFinite && $0.kind.isValid }
        for i in copy.controls.indices {
            copy.controls[i].x = min(1, max(0, copy.controls[i].x))
            copy.controls[i].y = min(1, max(0, copy.controls[i].y))
            copy.controls[i].size = min(160, max(44, copy.controls[i].size))
            copy.controls[i].opacity = min(1, max(0.1, copy.controls[i].opacity.isFinite ? copy.controls[i].opacity : copy.buttonOpacity))
        }
        return copy
    }

    static func directionKeys(dx: Double, dy: Double, deadZone: Double = 0.22,
                              mappings: [UInt8] = [0x1A, 0x1D, 0x16, 0x07]) -> [UInt8] {
        guard dx.isFinite, dy.isFinite, max(abs(dx), abs(dy)) > deadZone else { return [] }
        let keys = mappings.count == 4 ? mappings : [0x1A, 0x1D, 0x16, 0x07]
        var result: [UInt8] = []
        if abs(dx) > 0.34 { result.append(dx < 0 ? keys[1] : keys[3]) }
        if abs(dy) > 0.34 { result.append(dy < 0 ? keys[0] : keys[2]) }
        if result.isEmpty { result.append(abs(dx) > abs(dy) ? (dx < 0 ? keys[1] : keys[3]) : (dy < 0 ? keys[0] : keys[2])) }
        return result.sorted()
    }
}

struct GameMappingKeyState {
    private(set) var keysByTouch: [String: [UInt8]] = [:]
    var usages: [UInt8] { Array(Set(keysByTouch.values.flatMap { $0 })).sorted() }
    mutating func update(_ keys: [UInt8], for touch: String) { if keys.isEmpty { keysByTouch.removeValue(forKey: touch) } else { keysByTouch[touch] = keys } }
    mutating func release(_ touch: String) { keysByTouch.removeValue(forKey: touch) }
    mutating func clear() { keysByTouch.removeAll() }
}

struct GameMappingControl: Codable, Equatable, Identifiable {
    enum Kind: Codable, Equatable {
        case stick
        case key([UInt8])
        case mouse(UInt8)

        var isValid: Bool {
            switch self {
            case .stick: true
            case let .key(usages): VirtualKeyboardKey.isValidChord(usages)
            case let .mouse(button): (1...3).contains(button)
            }
        }
    }

    var id: String
    var label: String
    var kind: Kind
    var x: Double
    var y: Double
    var size: Double
    var opacity: Double

    static let defaults: [Self] = [
        .init(id: "move", label: "", kind: .stick, x: 0.13, y: 0.72, size: 174, opacity: 0.55),
        .init(id: "attack", label: "Attack", kind: .mouse(1), x: 0.88, y: 0.75, size: 80, opacity: 0.72),
        .init(id: "dash", label: "Dash", kind: .mouse(2), x: 0.73, y: 0.83, size: 66, opacity: 0.72),
        .init(id: "skill", label: "E", kind: .key([0x08]), x: 0.82, y: 0.53, size: 64, opacity: 0.72),
        .init(id: "burst", label: "Q", kind: .key([0x14]), x: 0.69, y: 0.44, size: 64, opacity: 0.72),
        .init(id: "jump", label: "Jump", kind: .key([0x2C]), x: 0.93, y: 0.53, size: 66, opacity: 0.72),
        .init(id: "character1", label: "1", kind: .key([0x1E]), x: 0.91, y: 0.22, size: 48, opacity: 0.72),
        .init(id: "character2", label: "2", kind: .key([0x1F]), x: 0.85, y: 0.22, size: 48, opacity: 0.72),
        .init(id: "character3", label: "3", kind: .key([0x20]), x: 0.79, y: 0.22, size: 48, opacity: 0.72),
        .init(id: "character4", label: "4", kind: .key([0x21]), x: 0.73, y: 0.22, size: 48, opacity: 0.72),
        .init(id: "interact", label: "F", kind: .key([0x09]), x: 0.53, y: 0.73, size: 58, opacity: 0.72),
        .init(id: "map", label: "M", kind: .key([0x10]), x: 0.08, y: 0.13, size: 50, opacity: 0.72)
    ]
}
