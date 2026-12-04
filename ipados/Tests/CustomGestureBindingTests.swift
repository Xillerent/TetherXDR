import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else { fatalError(message) }
}

@main
private enum CustomGestureBindingTests {
    static func main() {
        let suiteName = "TetherXDR.CustomGestureBindingTests"
        let defaults = UserDefaults(suiteName: suiteName)!
        defaults.removePersistentDomain(forName: suiteName)

        let defaultBindings = CustomGestureBindings.load(from: defaults)
        require(defaultBindings[.threeFingerDoubleTap].isEnabled,
                "The advertised three-finger gesture should be enabled by default")
        require(defaultBindings[.threeFingerDoubleTap].action == .toggleHUD,
                "The default three-finger action should toggle the HUD")
        require(!defaultBindings[.fourFingerDoubleTap].isEnabled,
                "The additional four-finger gesture should be off by default")
        require(defaultBindings[.fourFingerDoubleTap].action == .openSettings,
                "The disabled four-finger gesture should have a useful default action")

        var customized = defaultBindings
        customized[.threeFingerDoubleTap] = CustomGestureShortcut(isEnabled: false, action: .toggleOLEDProtection)
        customized[.fourFingerDoubleTap] = CustomGestureShortcut(isEnabled: true, action: .requestKeyframe)
        customized.save(to: defaults)
        require(CustomGestureBindings.load(from: defaults) == customized,
                "Each gesture's enabled state and action must persist independently")

        defaults.set("invalid-action", forKey: CustomGestureBindings.fourFingerActionKey)
        require(CustomGestureBindings.load(from: defaults)[.fourFingerDoubleTap].action == .openSettings,
                "Unknown saved actions should safely fall back without affecting the other gesture")

        defaults.removePersistentDomain(forName: suiteName)
        defaults.set(false, forKey: CustomGestureBindings.legacyEnabledKey)
        defaults.set(CustomGestureAction.openSettings.rawValue, forKey: CustomGestureBindings.legacyActionKey)
        let migrated = CustomGestureBindings.load(from: defaults)
        require(!migrated[.threeFingerDoubleTap].isEnabled && migrated[.threeFingerDoubleTap].action == .openSettings,
                "The previous single-gesture preference should migrate to the three-finger binding")
        require(!migrated[.fourFingerDoubleTap].isEnabled,
                "Migration should leave the additional gesture disabled")
        defaults.removePersistentDomain(forName: suiteName)
        print("Custom gesture bindings tests passed")
    }
}
