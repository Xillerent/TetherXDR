import Foundation

struct MouseModeSettings: Equatable {
    enum Button: Int, CaseIterable {
        case left, right, middle

        func title(chinese: Bool) -> String {
            switch self {
            case .left: return chinese ? "左键大小" : "Left Button Size"
            case .right: return chinese ? "右键大小" : "Right Button Size"
            case .middle: return chinese ? "中键大小" : "Middle Button Size"
            }
        }
    }

    static let sensitivityRange = 25.0...400.0
    static let buttonScaleRange = 0.75...1.6
    static let defaultSensitivity = 100.0

    private static let enabledKey = "TetherXDR.mouseModeEnabled"
    private static let sensitivityKey = "TetherXDR.mouseModeSensitivity"
    private static let opacityKey = "TetherXDR.mouseModeButtonOpacity"
    private static let scaleKey = "TetherXDR.mouseModeButtonScales"

    var isEnabled = false
    var sensitivity = MouseModeSettings.defaultSensitivity
    var buttonOpacity = 1.0
    private var buttonScales = Array(repeating: 1.0, count: Button.allCases.count)

    subscript(button: Button) -> Double {
        get { buttonScales[button.rawValue] }
        set { buttonScales[button.rawValue] = Self.bounded(newValue, to: Self.buttonScaleRange, fallback: 1) }
    }

    static func load(from defaults: UserDefaults = .standard) -> Self {
        var settings = Self()
        settings.isEnabled = defaults.bool(forKey: enabledKey)
        settings.sensitivity = bounded(defaults.object(forKey: sensitivityKey) as? Double,
                                      to: sensitivityRange, fallback: defaultSensitivity)
        settings.buttonOpacity = bounded(defaults.object(forKey: opacityKey) as? Double,
                                        to: VirtualKeyboardLayout.buttonOpacityRange, fallback: 1)
        if let scales = defaults.array(forKey: scaleKey) as? [Double], scales.count == Button.allCases.count {
            for button in Button.allCases { settings[button] = scales[button.rawValue] }
        }
        return settings
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(isEnabled, forKey: Self.enabledKey)
        defaults.set(sensitivity, forKey: Self.sensitivityKey)
        defaults.set(buttonOpacity, forKey: Self.opacityKey)
        defaults.set(buttonScales, forKey: Self.scaleKey)
    }

    private static func bounded(_ value: Double?, to range: ClosedRange<Double>, fallback: Double) -> Double {
        guard let value, value.isFinite else { return fallback }
        return min(max(value, range.lowerBound), range.upperBound)
    }
}
