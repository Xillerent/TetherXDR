import Foundation

enum PencilCursorVisibility: String, CaseIterable, Codable {
    case hover
    case contact
    case both
}

enum PencilCursorOutline: String, CaseIterable, Codable {
    case automatic
    case custom
}

struct PencilCursorSettings: Codable, Equatable {
    private static let storageKey = "TetherXDR.pencilCursor"

    var isEnabled = true
    var visibility: PencilCursorVisibility = .both
    var outline: PencilCursorOutline = .automatic
    var red = 0.0
    var green = 0.52
    var blue = 1.0

    static func load(from defaults: UserDefaults = .standard) -> Self {
        guard let data = defaults.data(forKey: storageKey),
              let value = try? JSONDecoder().decode(Self.self, from: data) else { return Self() }
        return value
    }

    func save(to defaults: UserDefaults = .standard) {
        guard let data = try? JSONEncoder().encode(self) else { return }
        defaults.set(data, forKey: Self.storageKey)
    }

    func isVisible(inContact: Bool) -> Bool {
        isEnabled && (visibility == .both || visibility == (inContact ? .contact : .hover))
    }
}
