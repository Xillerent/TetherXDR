import Foundation

@main
struct DisplayDefaultsTests {
    static func main() {
        let suite = "TetherXDR.tests.displays." + UUID().uuidString
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let a = TxdrDisplayTarget(id: "a", name: "A", width: 1920, height: 1080,
                                  scale: 100, refreshRate: 60, isPrimary: true, isHDR: false)
        let b = TxdrDisplayTarget(id: "b", name: "B", width: 2560, height: 1440,
                                  scale: 150, refreshRate: 60, isPrimary: false, isHDR: false)
        DisplayDefaults.save("a", host: "pc1", defaults: defaults)
        DisplayDefaults.save("b", host: "pc2", defaults: defaults)
        precondition(DisplayDefaults.load("pc1", defaults: defaults) == "a")
        precondition(DisplayDefaults.resolve("A", targets: [b, a])?.id == "a")
        precondition(DisplayDefaults.resolve("A", targets: [b]) == nil)
        precondition(DisplayDefaults.resolve("A", targets: [a, a]) == nil)
        precondition(DisplayDefaults.resolve("", targets: [a]) == nil)
        precondition(DisplayDefaults.hostKey(pairingKey: "", targets: [a, b]) ==
                     DisplayDefaults.hostKey(pairingKey: "", targets: [b, a]))
        precondition(DisplayDefaults.hostKey(pairingKey: "", targets: []) == nil)
        let renumbered = TxdrDisplayTarget(id: "new", name: "A", width: 1920, height: 1080,
                                          scale: 100, refreshRate: 60, isPrimary: true, isHDR: false)
        precondition(DisplayDefaults.resolve("A", targets: [renumbered])?.id == "new")
        precondition(DisplayDefaults.resolve("A", targets: [a, renumbered]) == nil)
        DisplayDefaults.save("", host: "pc1", defaults: defaults)
        precondition(DisplayDefaults.load("pc1", defaults: defaults) == "")
        DisplayDefaults.save(nil, host: "pc1", defaults: defaults)
        precondition(DisplayDefaults.load("pc1", defaults: defaults) == nil)
        precondition(DisplayDefaults.load("pc2", defaults: defaults) == "b")
    }
}
