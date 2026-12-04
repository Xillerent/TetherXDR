import UIKit

/// The app-wide interface style selected in Settings.
enum XDRAppAppearance: String, CaseIterable, Identifiable, Equatable {
    case system
    case light
    case dark

    static let defaultsKey = "TetherXDR.appearance"

    var id: String { rawValue }

    static func load(from defaults: UserDefaults = .standard) -> XDRAppAppearance {
        guard let rawValue = defaults.string(forKey: defaultsKey),
              let appearance = XDRAppAppearance(rawValue: rawValue) else { return .system }
        return appearance
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(rawValue, forKey: Self.defaultsKey)
    }

    var userInterfaceStyle: UIUserInterfaceStyle {
        switch self {
        case .system: .unspecified
        case .light: .light
        case .dark: .dark
        }
    }

    func apply(to window: UIWindow?) {
        window?.overrideUserInterfaceStyle = userInterfaceStyle
    }

    func title(chinese: Bool) -> String {
        switch self {
        case .system: chinese ? "跟随系统" : "Follow System"
        case .light: chinese ? "浅色" : "Light"
        case .dark: chinese ? "深色" : "Dark"
        }
    }
}
