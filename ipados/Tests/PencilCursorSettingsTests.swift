import Foundation

@main
struct PencilCursorSettingsTests {
    static func main() {
        var settings = PencilCursorSettings()
        precondition(settings.isEnabled && settings.outline == .automatic && settings.visibility == .both)
        precondition(settings.isVisible(inContact: false) && settings.isVisible(inContact: true))

        settings.visibility = .hover
        precondition(settings.isVisible(inContact: false) && !settings.isVisible(inContact: true))
        settings.visibility = .contact
        precondition(!settings.isVisible(inContact: false) && settings.isVisible(inContact: true))
        settings.isEnabled = false
        precondition(!settings.isVisible(inContact: false) && !settings.isVisible(inContact: true))

        let suite = "TetherXDR.PencilCursorTests.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        precondition(PencilCursorSettings.load(from: defaults) == PencilCursorSettings())
        settings.outline = .custom
        settings.red = 0.8
        settings.green = 0.14
        settings.blue = 0.57
        settings.save(to: defaults)
        precondition(PencilCursorSettings.load(from: defaults) == settings)
        print("Pencil cursor appearance, visibility and persistence passed")
    }
}
