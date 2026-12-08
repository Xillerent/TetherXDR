import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else { fatalError(message) }
}

@main
private enum GameMappingTests {
    static func main() throws {
        try testDefaultsAndIndependentPersistence()
        testSingleStickAndNoDirection()
        testPresetMigrationAndIsolation()
        testMouseAndModifierOrdering()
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
        require(legacy.movementUsages == [0x1A, 0x04, 0x16, 0x07], "Older profiles should receive the default WASD movement keys")
        store.removePersistentDomain(forName: "GameMappingTests")
    }

    private static func testEightWayDirections() {
        let vectors: [(Double, Double, [UInt8])] = [
            (0, -1, [0x1A]), (0, 1, [0x16]), (-1, 0, [0x04]), (1, 0, [0x07]),
            (-1, -1, [0x1A, 0x04]), (1, -1, [0x07, 0x1A]),
            (-1, 1, [0x16, 0x04]), (1, 1, [0x07, 0x16])
        ]
        for (dx, dy, expected) in vectors {
            require(GameMappingLayout.directionKeys(dx: dx, dy: dy) == expected.sorted(), "Stick direction should map to expected WASD keys")
        }
        require(GameMappingLayout.directionKeys(dx: 0.05, dy: 0.05).isEmpty, "Stick dead zone should release keys")
        require(GameMappingLayout.directionKeys(dx: -1, dy: 0, mappings: [0x1A, 0x04, 0x16, 0x07]) == [0x04], "Stick directions should honor remapped movement keys")
    }

    private static func testMultiTouchAggregationAndRelease() {
        var state = GameMappingKeyState()
        state.update([0x1A, 0x04], for: "diagonal")
        state.update([0x08], for: "skill")
        require(state.usages == [0x04, 0x08, 0x1A], "Simultaneous stick and action keys should be held together")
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

    private static func testSingleStickAndNoDirection() {
        var layout = GameMappingLayout.defaults
        layout.controls.removeFirst()
        require(layout.sanitized.controls.first?.kind == .stick, "Missing fixed stick must be restored")
        layout.controls = [GameMappingControl.defaults[0], GameMappingControl.defaults[0]]
        require(layout.sanitized.controls.count == 1, "Duplicate sticks must collapse to exactly one")
        layout.removeButton(id: "move")
        require(!layout.controls.isEmpty, "Removing the stick by ID is not allowed")
        layout.movementUsages = [0, 0x04, 0, 0x07]
        require(layout.sanitized.movementUsages == layout.movementUsages, "None directions must survive sanitization")
        require(GameMappingLayout.directionKeys(dx: 0, dy: -1, mappings: layout.movementUsages).isEmpty, "None direction emits no key")
        require(GameMappingLayout.directionKeys(dx: 1, dy: -1, mappings: layout.movementUsages) == [0x07], "Diagonal omits its unbound direction")
        let side = GameMappingLayout.mouseDirection(5)
        layout.movementUsages[0] = side
        require(layout.sanitized.movementUsages[0] == side && GameMappingLayout.directionMouse(side) == 5, "Mouse direction round-trips as ordinal, not an HID key")
        let bindings = GameMappingLayout.directionBindings(dx: 1, dy: -1, mappings: layout.movementUsages)
        require(bindings == [0x07, side], "Diagonal may hold a keyboard key and mouse button at once")
        require(GameMappingLayout.directionKeys(dx: 1, dy: -1, mappings: layout.movementUsages) == [0x07], "Never send a mouse token to the keyboard endpoint")
    }

    private static func testPresetMigrationAndIsolation() {
        let suite = "GameMappingProfilesTests-\(UUID().uuidString)"
        let store = UserDefaults(suiteName: suite)!
        defer { store.removePersistentDomain(forName: suite) }
        var old = GameMappingLayout.defaults
        old.movementUsages = [0x1A, 0x1D, 0, 0x07] // explicit legacy Z must not be silently converted to A
        old.save(to: store)
        var profiles = GameMappingProfiles.load(from: store)
        let first = profiles.selectedID
        require(profiles.activeLayout.movementUsages == old.movementUsages, "Migrate existing profile and directions")
        profiles.duplicateActive(named: "  Platformer  ")
        let copy = profiles.selectedID
        require(copy != first && profiles.presets.count == 2, "Save as must create and select an independent layout")
        profiles.activeLayout.addButton(kind: .mouse(5), label: "Dash")
        let id = profiles.activeLayout.controls.last!.id
        let lastIndex = profiles.activeLayout.controls.count - 1
        profiles.activeLayout.controls[lastIndex].cornerRadius = 23
        profiles.renameActive(to: "Test Layout")
        profiles.duplicateActive(named: " test layout ")
        require(profiles.presets.count == 2, "Duplicate names must be rejected")
        profiles.select(first)
        require(!profiles.activeLayout.controls.contains { $0.id == id }, "Editing the copy must not mutate original preset")
        profiles.select(copy)
        profiles.save(to: store)
        let reopened = GameMappingProfiles.load(from: store)
        require(reopened.selectedID == copy && reopened.activeLayout.controls.last?.cornerRadius == 23, "Selection and per-button edits must round-trip")
        require(reopened.presets.first { $0.id == copy }?.name == "Test Layout", "Preset rename must round-trip")
    }

    private static func testMouseAndModifierOrdering() {
        let masks = (1...5).map { GameMappingControl.Kind.mouse(UInt8($0)).mouseMask }
        require(masks == [1,2,4,8,16], "Middle and side button masks must be independent")
        var keys = GameMappingKeyState()
        keys.update([0xE0,0x06], for: "copy")
        require(keys.usages == [0xE0,0x06], "Game chords must send modifiers before regular keys")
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
