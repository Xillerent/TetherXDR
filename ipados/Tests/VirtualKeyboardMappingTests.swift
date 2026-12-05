import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else { fatalError(message) }
}

@main
private enum VirtualKeyboardMappingTests {
    static func main() throws {
        testANSI87KeyModelHasUniqueSupportedUsages()
        testKeyGeometryIsOrdered()
        testChordValidation()
        testSeparateDefaultPositions()
        try testPersistence()
        try testLegacyLayoutDecoding()
        testBatchVisibilityPreservesUnselectedMappings()
        testSanitization()
        print("Virtual keyboard mapping tests passed")
    }

    private static func testANSI87KeyModelHasUniqueSupportedUsages() {
        let keys = VirtualKeyboardKey.ansiTKL
        require(keys.count == 87, "ANSI TKL model should contain 87 keys")
        let expected = Set(Array(UInt8(0x04)...UInt8(0x31)) + Array(UInt8(0x33)...UInt8(0x52)) +
                           [0x65] + Array(UInt8(0xE0)...UInt8(0xE7)))
        require(Set(keys.map(\.usage)) == expected, "iPad key inventory must match the ANSI TKL usages accepted by Windows")
        require(keys.contains { $0.label == "Ins" } && keys.contains { $0.label == "PgDn" }, "Navigation block should be present")
        require(keys.contains { $0.label == "↑" } && keys.contains { $0.label == "←" }, "Arrow cluster should be present")
        require(keys.contains { $0.usage == 0xE7 }, "Standard right Win should replace hardware-specific Fn")
    }

    private static func testKeyGeometryIsOrdered() {
        let keys = VirtualKeyboardKey.ansiTKL
        require(keys.allSatisfy { $0.x.isFinite && $0.x >= 0 && $0.width > 0 && $0.y >= 0 && $0.y <= 5 }, "Key geometry should be finite and nonnegative")
        require(Set(keys.map { Int($0.y) }) == Set(0...5), "Six physical rows should be modeled")
        for row in 0...5 {
            let xs = keys.filter { Int($0.y) == row }.map(\.x)
            require(xs == xs.sorted(), "Physical row \(row) should stay ordered")
        }
        let up = keys.first { $0.label == "↑" }!
        let down = keys.first { $0.label == "↓" }!
        require(abs(up.x + up.width / 2 - (down.x + down.width / 2)) < 0.01,
                "Up arrow should sit directly above down arrow")
        let widest = keys.map { $0.x + $0.width }.max()!
        require(widest < 24, "Keyboard canvas should have a bounded TKL width")
    }

    private static func testChordValidation() {
        require(VirtualKeyboardKey.isValidChord([0xE0, 0xE2, 0x1E]), "Ctrl+Alt+1 should be valid")
        require(VirtualKeyboardKey.isValidChord([0xE5, 0x04]), "Right Shift+A should be valid")
        require(!VirtualKeyboardKey.isValidChord([]), "Empty chord should be invalid")
        require(!VirtualKeyboardKey.isValidChord([0x1E, 0xE0]), "Modifier must precede key")
        require(!VirtualKeyboardKey.isValidChord([0xE0, 0xE0, 0x1E]), "Duplicate usage should be invalid")
        require(!VirtualKeyboardKey.isValidChord([0xFF]), "Unsupported usage should be invalid")
    }

    private static func testSeparateDefaultPositions() {
        var layout = VirtualKeyboardLayout.defaults
        for key: UInt8 in [0xE2, 0x1E, 0x04, 0x05] {
            let position = layout.nextButtonPosition()
            require(!layout.buttons.contains { $0.x == position.x && $0.y == position.y },
                    "New keys should occupy different default positions")
            layout.buttons.append(VirtualKeyboardButton(usages: [key], x: position.x, y: position.y, size: 64))
        }
    }

    private static func testPersistence() throws {
        let store = UserDefaults(suiteName: "VirtualKeyboardMappingTests")!
        store.removePersistentDomain(forName: "VirtualKeyboardMappingTests")
        let button = VirtualKeyboardButton(usages: [0xE0, 0x1E], x: 0.4, y: 0.7, size: 72, customLabel: "Ctrl+1", isHidden: true)
        let layout = VirtualKeyboardLayout(isEnabled: true, buttons: [button], buttonOpacity: 0.42)
        layout.save(to: store)
        let decoded = VirtualKeyboardLayout.load(from: store)
        require(decoded == layout, "Saved layout should decode identically")
        require(decoded.buttons.first?.id == button.id, "Button identity should persist")
        require(decoded.buttons.first?.isHidden == true, "Hidden mapping state should persist")
        store.removePersistentDomain(forName: "VirtualKeyboardMappingTests")
    }

    private static func testSanitization() {
        let bad = VirtualKeyboardButton(usages: [0x1E, 0xE0], x: -0.2, y: 1.4, size: 12)
        let good = VirtualKeyboardButton(usages: [0xE0, 0x1E], x: -0.2, y: 1.4, size: 12)
        let clean = VirtualKeyboardLayout(isEnabled: true, buttons: [bad, good], buttonOpacity: -0.25).sanitized
        require(clean.buttons.count == 1, "Invalid chord should be removed")
        require(clean.buttons[0].x == 0 && clean.buttons[0].y == 1, "Positions should clamp to normalized bounds")
        require(clean.buttons[0].size == VirtualKeyboardButtonMetrics.sizeRange.lowerBound, "Button size should clamp to minimum")
        require(clean.buttonOpacity == VirtualKeyboardLayout.buttonOpacityRange.lowerBound, "Opacity should clamp to minimum")
    }

    private static func testLegacyLayoutDecoding() throws {
        let data = #"{"isEnabled":true,"buttons":[{"id":"00000000-0000-0000-0000-000000000001","usages":[224,30],"x":0.25,"y":0.75,"size":72}]}"#.data(using: .utf8)!
        let decoded = try JSONDecoder().decode(VirtualKeyboardLayout.self, from: data)
        let button = decoded.buttons[0]
        require(button.x == 0.25 && button.y == 0.75 && button.size == 72, "Older saved geometry must remain unchanged")
        require(button.widthScale == 1 && button.heightScale == 1 && button.cornerRadius == 14,
                "Older layouts should decode as square keys with the previous radius")
        require(!button.isHidden, "Older mappings should default to visible")
        require(decoded.buttonOpacity == 1, "Older layouts should retain their original key opacity")
    }

    private static func testBatchVisibilityPreservesUnselectedMappings() {
        let visible = VirtualKeyboardButton(usages: [0x1E], x: 0.1, y: 0.1, size: 64)
        let hidden = VirtualKeyboardButton(usages: [0x1F], x: 0.2, y: 0.1, size: 64, isHidden: true)
        var layout = VirtualKeyboardLayout(isEnabled: true, buttons: [visible, hidden])
        layout.setHidden(true, for: [visible.id, hidden.id])
        require(layout.buttons.allSatisfy(\.isHidden), "Batch hide should hide all selected mappings")
        layout.setHidden(false, for: [visible.id])
        require(layout.buttons[0].isHidden == false && layout.buttons[1].isHidden,
                "Batch restore should only affect selected items, including mixed prior states")
        layout.setHidden(false, for: [hidden.id])
        require(layout.buttons.allSatisfy { !$0.isHidden }, "Hidden mappings should be individually restorable")
    }
}
