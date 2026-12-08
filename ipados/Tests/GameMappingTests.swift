import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else { fatalError(message) }
}

@main
private enum GameMappingTests {
    static func main() throws {
        try testDefaultsAndIndependentPersistence()
        testEightWayDirections()
        testMultiTouchAggregationAndRelease()
        testSanitization()
        print("Game mapping tests passed")
    }

    private static func testDefaultsAndIndependentPersistence() throws {
        var layout = GameMappingLayout.defaults
        require(layout.controls.first?.kind == .stick, "Game profile should start with a movement stick")
        require(layout.controls.contains { $0.id == "attack" && $0.kind == .mouse(1) }, "Attack should map to left mouse")
        require(layout.controls.contains { $0.id == "dash" && $0.kind == .mouse(2) }, "Dash should map to right mouse")
        require(layout.controls.contains { $0.id == "skill" && $0.kind == .key([0x08]) }, "Skill should map to E")
        require(layout.controls.contains { $0.id == "burst" && $0.kind == .key([0x14]) }, "Burst should map to Q")
        let store = UserDefaults(suiteName: "GameMappingTests")!
        store.removePersistentDomain(forName: "GameMappingTests")
        layout.controls[0].x = 0.31
        layout.save(to: store)
        let decoded = GameMappingLayout.load(from: store)
        require(decoded.controls[0].x == 0.31, "Game profile should persist separately")
        require(VirtualKeyboardLayout.load(from: store) == .defaults, "Game profile should not overwrite normal keyboard mapping")
        let legacy = try JSONDecoder().decode(GameMappingLayout.self, from: Data("{\"controls\":[],\"buttonOpacity\":0.5}".utf8))
        require(legacy.movementUsages == [0x1A, 0x1D, 0x16, 0x07], "Older profiles should receive the default WASD movement keys")
        store.removePersistentDomain(forName: "GameMappingTests")
    }

    private static func testEightWayDirections() {
        let vectors: [(Double, Double, [UInt8])] = [
            (0, -1, [0x1A]), (0, 1, [0x16]), (-1, 0, [0x1D]), (1, 0, [0x07]),
            (-1, -1, [0x1A, 0x1D]), (1, -1, [0x07, 0x1A]),
            (-1, 1, [0x16, 0x1D]), (1, 1, [0x07, 0x16])
        ]
        for (dx, dy, expected) in vectors {
            require(GameMappingLayout.directionKeys(dx: dx, dy: dy) == expected.sorted(), "Stick direction should map to expected WASD keys")
        }
        require(GameMappingLayout.directionKeys(dx: 0.05, dy: 0.05).isEmpty, "Stick dead zone should release keys")
        require(GameMappingLayout.directionKeys(dx: -1, dy: 0, mappings: [0x1A, 0x04, 0x16, 0x07]) == [0x04], "Stick directions should honor remapped movement keys")
    }

    private static func testMultiTouchAggregationAndRelease() {
        var state = GameMappingKeyState()
        state.update([0x1A, 0x1D], for: "diagonal")
        state.update([0x08], for: "skill")
        require(state.usages == [0x08, 0x1A, 0x1D], "Simultaneous stick and action keys should be held together")
        state.release("diagonal")
        require(state.usages == [0x08], "Releasing the stick should preserve other touches")
        state.clear()
        require(state.usages.isEmpty, "Clear should release every held key")
        state.update([0x1A], for: "move-up")
        state.update([0x1A], for: "action-W")
        state.release("move-up")
        require(state.usages == [0x1A], "Overlapping mappings should keep a shared key held until the last touch ends")
        state.release("action-W")
        require(state.usages.isEmpty, "Overlapping key should release after its final owner ends")
    }

    private static func testSanitization() {
        var layout = GameMappingLayout.defaults
        layout.buttonOpacity = .infinity
        layout.controls[0].x = 4
        layout.controls[0].opacity = -1
        let clean = layout.sanitized
        require(clean.buttonOpacity == 0.72, "Invalid global opacity should use a safe default")
        require(clean.controls[0].x == 1 && clean.controls[0].opacity == 0.1, "Control geometry and opacity should clamp to valid ranges")
    }
}
