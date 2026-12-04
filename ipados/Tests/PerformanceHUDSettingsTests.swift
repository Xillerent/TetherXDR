import Foundation

@main
struct PerformanceHUDSettingsTests {
    static func main() {
        let suite = "TetherXDR.PerformanceHUDTests.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let baseline = PerformanceHUDSettings.load(from: defaults)
        precondition(baseline.selectedCount == 21)
        precondition(baseline[.connection] && baseline[.outputVerdict] && baseline[.total])
        precondition(!baseline[.pipelineFPS] && !baseline[.thermalState])

        var selection = baseline
        selection[.connection] = false
        selection[.pipelineFPS] = true
        selection.save(to: defaults)
        precondition(PerformanceHUDSettings.load(from: defaults) == selection)
        precondition(selection.line([(.connection, "USB"), (.pipelineFPS, "59/59"), (.decoder, nil),
                                     (.streamSize, "2420×1668")]) == "59/59 · 2420×1668")
        precondition(selection.line([(.connection, "USB"), (.decoder, nil)]) == nil)

        selection.setAll(false)
        selection.save(to: defaults)
        precondition(PerformanceHUDSettings.load(from: defaults).selectedCount == 0)
        selection.setAll(true)
        precondition(selection.selectedCount == PerformanceHUDMetric.allCases.count)
        baseline.save(to: defaults)
        precondition(PerformanceHUDSettings.load(from: defaults) == baseline)
        print("Performance HUD defaults, individual selection, formatting and persistence passed")
    }
}
