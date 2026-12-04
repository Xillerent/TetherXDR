import Foundation

enum CustomGestureID: String, CaseIterable, Hashable, Identifiable {
    case threeFingerDoubleTap
    case fourFingerDoubleTap

    var id: String { rawValue }
    var touchCount: Int { self == .threeFingerDoubleTap ? 3 : 4 }

    func title(chinese: Bool) -> String {
        switch self {
        case .threeFingerDoubleTap: return chinese ? "三指双击" : "Three-Finger Double-Tap"
        case .fourFingerDoubleTap: return chinese ? "四指双击" : "Four-Finger Double-Tap"
        }
    }
}

/// Local actions that do not inject or reinterpret Windows input.
enum CustomGestureAction: String, CaseIterable, Identifiable, Hashable {
    case toggleHUD
    case openSettings
    case requestKeyframe
    case toggleOLEDProtection

    var id: String { rawValue }

    func title(chinese: Bool) -> String {
        switch self {
        case .toggleHUD: return chinese ? "切换性能浮窗" : "Toggle Performance HUD"
        case .openSettings: return chinese ? "打开设置" : "Open Settings"
        case .requestKeyframe: return chinese ? "请求刷新关键帧" : "Request Keyframe"
        case .toggleOLEDProtection: return chinese ? "切换 OLED 护屏" : "Toggle OLED Care"
        }
    }
}

struct CustomGestureShortcut: Equatable {
    var isEnabled: Bool
    var action: CustomGestureAction
}

struct CustomGestureBindings: Equatable {
    static let threeFingerEnabledKey = "TetherXDR.gesture.threeFingerDoubleTap.enabled"
    static let threeFingerActionKey = "TetherXDR.gesture.threeFingerDoubleTap.action"
    static let fourFingerEnabledKey = "TetherXDR.gesture.fourFingerDoubleTap.enabled"
    static let fourFingerActionKey = "TetherXDR.gesture.fourFingerDoubleTap.action"

    // Compatibility with alpha.21's original single-binding preference.
    static let legacyEnabledKey = "TetherXDR.customGestureEnabled"
    static let legacyActionKey = "TetherXDR.customGestureAction"

    var threeFingerDoubleTap: CustomGestureShortcut
    var fourFingerDoubleTap: CustomGestureShortcut

    subscript(_ gesture: CustomGestureID) -> CustomGestureShortcut {
        get {
            switch gesture {
            case .threeFingerDoubleTap: return threeFingerDoubleTap
            case .fourFingerDoubleTap: return fourFingerDoubleTap
            }
        }
        set {
            switch gesture {
            case .threeFingerDoubleTap: threeFingerDoubleTap = newValue
            case .fourFingerDoubleTap: fourFingerDoubleTap = newValue
            }
        }
    }

    static func load(from defaults: UserDefaults = .standard) -> CustomGestureBindings {
        let threeEnabled = defaults.object(forKey: threeFingerEnabledKey) as? Bool
            ?? defaults.object(forKey: legacyEnabledKey) as? Bool ?? true
        let threeAction = defaults.string(forKey: threeFingerActionKey)
            ?? defaults.string(forKey: legacyActionKey)
        return CustomGestureBindings(
            threeFingerDoubleTap: CustomGestureShortcut(
                isEnabled: threeEnabled,
                action: threeAction.flatMap(CustomGestureAction.init(rawValue:)) ?? .toggleHUD),
            fourFingerDoubleTap: CustomGestureShortcut(
                isEnabled: defaults.object(forKey: fourFingerEnabledKey) as? Bool ?? false,
                action: defaults.string(forKey: fourFingerActionKey)
                    .flatMap(CustomGestureAction.init(rawValue:)) ?? .openSettings))
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(threeFingerDoubleTap.isEnabled, forKey: Self.threeFingerEnabledKey)
        defaults.set(threeFingerDoubleTap.action.rawValue, forKey: Self.threeFingerActionKey)
        defaults.set(fourFingerDoubleTap.isEnabled, forKey: Self.fourFingerEnabledKey)
        defaults.set(fourFingerDoubleTap.action.rawValue, forKey: Self.fourFingerActionKey)
    }
}
