import Foundation

/// Persistent percentage multiplier for relative game camera swipes.
enum GameSwipeSensitivity {
    static let storageKey = "TetherXDR.gameSwipeSensitivityPercentage"
    static let defaultPercentage = 100
    static let percentageRange = 25...400

    static func clamped(_ percentage: Int) -> Int {
        min(max(percentage, percentageRange.lowerBound), percentageRange.upperBound)
    }

    /// Reads the preference once, such as when a finger contact begins.
    static func load(from defaults: UserDefaults = .standard) -> Int {
        guard defaults.object(forKey: storageKey) != nil else { return defaultPercentage }
        return clamped(defaults.integer(forKey: storageKey))
    }
}
