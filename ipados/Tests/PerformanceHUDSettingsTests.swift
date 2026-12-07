import Foundation

@main
struct PerformanceHUDSettingsTests {
    static func main() {
        let suite = "TetherXDR.PerformanceHUDTests.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let baseline = PerformanceHUDSettings.load(from: defaults)
        precondition(baseline.selectedCount == 22)
        precondition(baseline[.linkAdaptation])
        precondition(baseline[.connection] && baseline[.outputVerdict] && baseline[.total])
        precondition(!baseline[.pipelineFPS] && !baseline[.thermalState])
        precondition(!baseline[.sessionTraffic] && !baseline[.connectionLatency] && !baseline[.packetLoss])

        var selection = baseline
        selection[.connection] = false
        selection[.pipelineFPS] = true
        selection[.sessionTraffic] = true
        selection[.connectionLatency] = true
        selection[.packetLoss] = true
        selection[.linkAdaptation] = false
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
        let traffic = StreamTrafficCounter()
        precondition(traffic.total == 0)
        traffic.record(2_000)
        traffic.record(120)
        precondition(traffic.total == 2_120)
        traffic.reset()
        traffic.record(240)
        precondition(traffic.total == 240)
        print("Performance HUD defaults, individual selection, formatting and persistence passed")
    }
}
