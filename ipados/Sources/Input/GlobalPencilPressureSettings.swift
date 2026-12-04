import Foundation

enum GlobalPencilPressureSettings {
    static let defaultsKey = "TetherXDR.globalPencilPressurePercent"

    static func load(from defaults: UserDefaults = .standard) -> Int {
        guard defaults.object(forKey: defaultsKey) != nil else {
            return TxdrPenModifierFlags.defaultGlobalPressurePercent
        }
        let stored = defaults.integer(forKey: defaultsKey)
        return min(max(stored, TxdrPenModifierFlags.globalPressureRange.lowerBound),
                   TxdrPenModifierFlags.globalPressureRange.upperBound)
    }

    static func save(_ percent: Int, to defaults: UserDefaults = .standard) {
        let bounded = min(max(percent, TxdrPenModifierFlags.globalPressureRange.lowerBound),
                          TxdrPenModifierFlags.globalPressureRange.upperBound)
        defaults.set(bounded, forKey: defaultsKey)
    }
}
