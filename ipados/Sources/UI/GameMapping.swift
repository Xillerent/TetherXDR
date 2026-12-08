import Foundation

/// Runtime profile coordinates are normalized over the available travel (bounds minus control size).
struct GameMappingLayout: Codable, Equatable {
    static let storageKey = "TetherXDR.gameMapping.layout" // legacy, never destroyed on migration
    static let defaultMovement: [UInt8] = [0x1A, 0x04, 0x16, 0x07] // W, A, S, D
    static let defaults = Self(controls: GameMappingControl.defaults, buttonOpacity: 0.72)
    var controls: [GameMappingControl]
    var buttonOpacity: Double
    /// Up, left, down, right: 0=None, HID for a key, or profile-only 0xF1...0xF5 for a mouse button.
    var movementUsages: [UInt8]

    private enum CodingKeys: String, CodingKey { case controls, buttonOpacity, movementUsages }
    init(controls: [GameMappingControl], buttonOpacity: Double, movementUsages: [UInt8] = GameMappingLayout.defaultMovement) {
        self.controls = controls; self.buttonOpacity = buttonOpacity; self.movementUsages = movementUsages
    }
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        controls = try c.decode([GameMappingControl].self, forKey: .controls)
        buttonOpacity = try c.decodeIfPresent(Double.self, forKey: .buttonOpacity) ?? 0.72
        movementUsages = try c.decodeIfPresent([UInt8].self, forKey: .movementUsages) ?? Self.defaultMovement
    }
    static func load(from store: UserDefaults = .standard) -> Self {
        guard let data = store.data(forKey: storageKey),
              let value = try? JSONDecoder().decode(Self.self, from: data) else { return .defaults }
        return value.sanitized
    }
    func save(to store: UserDefaults = .standard) {
        guard let data = try? JSONEncoder().encode(sanitized) else { return }
        store.set(data, forKey: Self.storageKey)
    }

    var sanitized: Self {
        var copy = self
        copy.buttonOpacity = min(1, max(0.1, buttonOpacity.isFinite ? buttonOpacity : 0.72))
        copy.movementUsages = Self.defaultMovement.indices.map { index in
            guard movementUsages.indices.contains(index) else { return Self.defaultMovement[index] }
            let key = movementUsages[index]
            return key == 0 || Self.directionMouse(key) != nil || VirtualKeyboardKey.supportedUsages.contains(key) ? key : Self.defaultMovement[index]
        }
        var stick = controls.first(where: { $0.kind == .stick }) ?? GameMappingControl.defaults[0]
        stick.id = "move"; stick.kind = .stick
        var ids: Set<String> = [stick.id]
        let actions = controls.filter { control in
            control.kind != .stick && control.kind.isValid && !control.id.isEmpty && ids.insert(control.id).inserted
        }
        copy.controls = ([stick] + actions).map { stored in
            var control = stored
            let isStick = control.kind == .stick
            control.x = min(1, max(0, control.x.isFinite ? control.x : 0.5))
            control.y = min(1, max(0, control.y.isFinite ? control.y : 0.5))
            control.size = min(isStick ? 200 : 160, max(44, control.size.isFinite ? control.size : (isStick ? 174 : 64)))
            control.opacity = min(1, max(0.1, control.opacity.isFinite ? control.opacity : 0.72))
            control.cornerRadius = min(80, max(0, control.cornerRadius.isFinite ? control.cornerRadius : 16))
            return control
        }
        return copy
    }

    mutating func addButton(kind: GameMappingControl.Kind, label: String) {
        guard kind != .stick, kind.isValid else { return }
        let xs = [0.5, 0.3, 0.7, 0.12, 0.88], ys = [0.65, 0.45, 0.83, 0.24, 0.07]
        let positions = ys.flatMap { y in xs.map { x in (x,y) } }
        let spot = positions.first { p in !controls.contains { abs($0.x-p.0) < 0.14 && abs($0.y-p.1) < 0.15 } } ?? (0.5,0.5)
        controls.append(.init(id: UUID().uuidString, label: label, kind: kind, x: spot.0, y: spot.1, size: 64, opacity: 0.9))
    }
    mutating func removeButton(id: String) {
        controls.removeAll { $0.id == id && $0.kind != .stick }
    }

    static func mouseDirection(_ ordinal: UInt8) -> UInt8 { (1...5).contains(ordinal) ? 0xF0 + ordinal : 0 }
    static func directionMouse(_ code: UInt8) -> UInt8? { (0xF1...0xF5).contains(code) ? code - 0xF0 : nil }

    static func directionKeys(dx: Double, dy: Double, deadZone: Double = 0.22,
                              mappings: [UInt8] = GameMappingLayout.defaultMovement) -> [UInt8] {
        directionBindings(dx: dx, dy: dy, deadZone: deadZone, mappings: mappings)
            .filter { Self.directionMouse($0) == nil }
    }
    static func directionBindings(dx: Double, dy: Double, deadZone: Double = 0.22,
                                  mappings: [UInt8] = GameMappingLayout.defaultMovement) -> [UInt8] {
        guard dx.isFinite, dy.isFinite, max(abs(dx), abs(dy)) > deadZone else { return [] }
        let keys = mappings.count == 4 ? mappings : Self.defaultMovement
        var directions: [Int] = []
        if abs(dx) > 0.34 { directions.append(dx < 0 ? 1 : 3) }
        if abs(dy) > 0.34 { directions.append(dy < 0 ? 0 : 2) }
        if directions.isEmpty { directions = [abs(dx) > abs(dy) ? (dx < 0 ? 1 : 3) : (dy < 0 ? 0 : 2)] }
        return Array(Set(directions.map { keys[$0] }.filter { $0 != 0 })).sorted()
    }
}

/// Isolated copies of the whole layout, including labels, positions and unbound directions.
struct GameMappingPreset: Codable, Equatable, Identifiable {
    var id: UUID
    var name: String
    var layout: GameMappingLayout
}
struct GameMappingProfiles: Codable, Equatable {
    static let storageKey = "TetherXDR.gameMapping.presets.v1"
    static let defaultID = UUID(uuidString: "00000000-0000-0000-0000-000000000001")!
    private(set) var presets: [GameMappingPreset]
    private(set) var selectedID: UUID

    var activeLayout: GameMappingLayout {
        get { presets.first { $0.id == selectedID }?.layout ?? .defaults }
        set { if let i = presets.firstIndex(where: { $0.id == selectedID }) { presets[i].layout = newValue.sanitized } }
    }
    static func load(from store: UserDefaults = .standard) -> Self {
        if let data = store.data(forKey: storageKey), var result = try? JSONDecoder().decode(Self.self, from: data) {
            var ids = Set<UUID>()
            result.presets = result.presets.filter { ids.insert($0.id).inserted }.map {
                GameMappingPreset(id: $0.id, name: cleanName($0.name).isEmpty ? "Layout" : cleanName($0.name), layout: $0.layout.sanitized)
            }
            if let first = result.presets.first {
                if !ids.contains(result.selectedID) { result.selectedID = first.id }
                return result
            }
        }
        return .init(presets: [.init(id: defaultID, name: "默认 / Default", layout: .load(from: store))], selectedID: defaultID)
    }
    func save(to store: UserDefaults = .standard) {
        guard let data = try? JSONEncoder().encode(self) else { return }
        store.set(data, forKey: Self.storageKey)
    }
    private static func cleanName(_ name: String) -> String { String(name.trimmingCharacters(in: .whitespacesAndNewlines).prefix(64)) }
    func canUseName(_ name: String, excluding id: UUID? = nil) -> Bool {
        let cleaned = Self.cleanName(name)
        return !cleaned.isEmpty && !presets.contains { $0.id != id && $0.name.caseInsensitiveCompare(cleaned) == .orderedSame }
    }
    mutating func select(_ id: UUID) { if presets.contains(where: { $0.id == id }) { selectedID = id } }
    mutating func duplicateActive(named name: String) {
        guard canUseName(name) else { return }
        let copy = GameMappingPreset(id: UUID(), name: Self.cleanName(name), layout: activeLayout)
        presets.append(copy); selectedID = copy.id
    }
    mutating func renameActive(to name: String) {
        guard canUseName(name, excluding: selectedID), let i = presets.firstIndex(where: { $0.id == selectedID }) else { return }
        presets[i].name = Self.cleanName(name)
    }
}

struct GameMappingKeyState {
    private(set) var keysByTouch: [String: [UInt8]] = [:]
    var usages: [UInt8] {
        let all = Set(keysByTouch.values.flatMap { $0 })
        return all.filter { $0 >= 0xE0 }.sorted() + all.filter { $0 < 0xE0 }.sorted()
    }
    mutating func update(_ keys: [UInt8], for touch: String) {
        if keys.isEmpty { keysByTouch.removeValue(forKey: touch) } else { keysByTouch[touch] = keys }
    }
    mutating func release(_ touch: String) { keysByTouch.removeValue(forKey: touch) }
    mutating func clear() { keysByTouch.removeAll() }
}

struct GameMappingControl: Codable, Equatable, Identifiable {
    enum Kind: Codable, Equatable {
        case stick
        case key([UInt8])
        /// Persisted ordinals, not a bit mask. 3 in old layouts means middle.
        case mouse(UInt8)
        var isValid: Bool {
            switch self {
            case .stick: return true
            case let .key(usages): return VirtualKeyboardKey.isValidChord(usages)
            case let .mouse(button): return (1...5).contains(button)
            }
        }
        var mouseMask: UInt8 {
            guard case let .mouse(button) = self, (1...5).contains(button) else { return 0 }
            return UInt8(1) << (button - 1)
        }
    }
    var id: String
    var label: String
    var kind: Kind
    var x: Double
    var y: Double
    var size: Double
    var opacity: Double
    var cornerRadius: Double
    init(id: String, label: String, kind: Kind, x: Double, y: Double, size: Double, opacity: Double, cornerRadius: Double = 16) {
        self.id = id; self.label = label; self.kind = kind; self.x = x; self.y = y
        self.size = size; self.opacity = opacity; self.cornerRadius = cornerRadius
    }
    private enum CodingKeys: String, CodingKey { case id, label, kind, x, y, size, opacity, cornerRadius }
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(String.self, forKey: .id)
        label = try c.decode(String.self, forKey: .label)
        kind = try c.decode(Kind.self, forKey: .kind)
        x = try c.decode(Double.self, forKey: .x); y = try c.decode(Double.self, forKey: .y)
        size = try c.decode(Double.self, forKey: .size); opacity = try c.decode(Double.self, forKey: .opacity)
        cornerRadius = try c.decodeIfPresent(Double.self, forKey: .cornerRadius) ?? min(22, size * 0.28)
    }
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
