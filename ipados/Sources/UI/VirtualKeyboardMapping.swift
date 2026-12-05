import Foundation

/// A floating touch button that sends one HID key or a modifier-first chord.
struct VirtualKeyboardButton: Identifiable, Codable, Equatable {
    var id: UUID = UUID()
    var usages: [UInt8]
    /// Normalized position in the available overlay area.
    var x: Double
    var y: Double
    var size: Double
    var customLabel: String? = nil
    /// Independent transform scales. Missing values preserve older square buttons.
    var widthScale: Double = 1
    var heightScale: Double = 1
    /// Per-button corner radius in points; 14 preserves the original appearance.
    var cornerRadius: Double = 14
    /// Hidden mappings stay saved but are omitted from the floating overlay.
    var isHidden: Bool = false

    private enum CodingKeys: String, CodingKey { case id, usages, x, y, size, customLabel, widthScale, heightScale, cornerRadius, isHidden }

    init(id: UUID = UUID(), usages: [UInt8], x: Double, y: Double, size: Double,
         customLabel: String? = nil, widthScale: Double = 1, heightScale: Double = 1,
         cornerRadius: Double = 14, isHidden: Bool = false) {
        self.id = id
        self.usages = usages
        self.x = x
        self.y = y
        self.size = size
        self.customLabel = customLabel
        self.widthScale = widthScale
        self.heightScale = heightScale
        self.cornerRadius = cornerRadius
        self.isHidden = isHidden
    }

    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        id = try values.decodeIfPresent(UUID.self, forKey: .id) ?? UUID()
        usages = try values.decode([UInt8].self, forKey: .usages)
        x = try values.decode(Double.self, forKey: .x)
        y = try values.decode(Double.self, forKey: .y)
        size = try values.decode(Double.self, forKey: .size)
        customLabel = try values.decodeIfPresent(String.self, forKey: .customLabel)
        widthScale = try values.decodeIfPresent(Double.self, forKey: .widthScale) ?? 1
        heightScale = try values.decodeIfPresent(Double.self, forKey: .heightScale) ?? 1
        cornerRadius = try values.decodeIfPresent(Double.self, forKey: .cornerRadius) ?? 14
        isHidden = try values.decodeIfPresent(Bool.self, forKey: .isHidden) ?? false
    }

    func title(chinese: Bool) -> String {
        if let customLabel, !customLabel.isEmpty { return customLabel }
        return usages.map { VirtualKeyboardKey.title(for: $0, chinese: chinese) }.joined(separator: "+")
    }

    var isValid: Bool { VirtualKeyboardKey.isValidChord(usages) }
}

struct VirtualKeyboardLayout: Codable, Equatable {
    static let storageKey = "TetherXDR.virtualKeyboard.layout"
    static let buttonOpacityRange = 0.1...1.0
    var isEnabled: Bool
    var buttons: [VirtualKeyboardButton]
    var buttonOpacity: Double

    static let defaults = VirtualKeyboardLayout(isEnabled: false, buttons: [])

    private enum CodingKeys: String, CodingKey { case isEnabled, buttons, buttonOpacity }

    init(isEnabled: Bool, buttons: [VirtualKeyboardButton], buttonOpacity: Double = 1) {
        self.isEnabled = isEnabled
        self.buttons = buttons
        self.buttonOpacity = buttonOpacity
    }

    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        isEnabled = try values.decode(Bool.self, forKey: .isEnabled)
        buttons = try values.decode([VirtualKeyboardButton].self, forKey: .buttons)
        buttonOpacity = (try? values.decode(Double.self, forKey: .buttonOpacity)) ?? 1
    }

    static func load(from defaultsStore: UserDefaults = .standard) -> VirtualKeyboardLayout {
        guard let data = defaultsStore.data(forKey: storageKey),
              let value = try? JSONDecoder().decode(Self.self, from: data) else { return .defaults }
        return value.sanitized
    }

    func save(to defaultsStore: UserDefaults = .standard) {
        guard let data = try? JSONEncoder().encode(sanitized) else { return }
        defaultsStore.set(data, forKey: Self.storageKey)
    }

    func nextButtonPosition() -> (x: Double, y: Double) {
        let columns = [0.04, 0.25, 0.46, 0.67, 0.88]
        let rows = [0.87, 0.67, 0.47, 0.27, 0.07]
        for y in rows {
            for x in columns where !buttons.contains(where: { abs($0.x - x) < 0.16 && abs($0.y - y) < 0.16 }) {
                return (x, y)
            }
        }
        return (0.04, 0.87)
    }

    mutating func setHidden(_ hidden: Bool, for ids: Set<UUID>) {
        for index in buttons.indices where ids.contains(buttons[index].id) {
            buttons[index].isHidden = hidden
        }
    }

    var sanitized: Self {
        var copy = self
        copy.buttonOpacity = min(Self.buttonOpacityRange.upperBound,
                                 max(Self.buttonOpacityRange.lowerBound, buttonOpacity.isFinite ? buttonOpacity : 1))
        copy.buttons = buttons.filter { $0.isValid && $0.x.isFinite && $0.y.isFinite && $0.size.isFinite }
            .map { button in
                var b = button
                b.x = min(1, max(0, b.x)); b.y = min(1, max(0, b.y))
                b.size = min(VirtualKeyboardButtonMetrics.sizeRange.upperBound,
                             max(VirtualKeyboardButtonMetrics.sizeRange.lowerBound, b.size))
                b.widthScale = min(VirtualKeyboardButtonMetrics.transformScaleRange.upperBound,
                                   max(VirtualKeyboardButtonMetrics.transformScaleRange.lowerBound, b.widthScale.isFinite ? b.widthScale : 1))
                b.heightScale = min(VirtualKeyboardButtonMetrics.transformScaleRange.upperBound,
                                    max(VirtualKeyboardButtonMetrics.transformScaleRange.lowerBound, b.heightScale.isFinite ? b.heightScale : 1))
                b.cornerRadius = min(VirtualKeyboardButtonMetrics.cornerRadiusRange.upperBound,
                                     max(VirtualKeyboardButtonMetrics.cornerRadiusRange.lowerBound, b.cornerRadius.isFinite ? b.cornerRadius : 14))
                return b
            }
        return copy
    }
}

enum VirtualKeyboardButtonMetrics {
    static let sizeRange: ClosedRange<Double> = 44...160
    static let defaultSize = 64.0
    static let transformScaleRange: ClosedRange<Double> = 0.6...3.0
    static let cornerRadiusRange: ClosedRange<Double> = 0...80
}

/// USB HID Usage Tables, Keyboard/Keypad page (0x07), in ANSI TKL physical order.
enum VirtualKeyboardKey {
    struct Key: Identifiable, Equatable {
        var usage: UInt8
        var label: String
        var x: Double
        var y: Double
        var width: Double = 1
        var id: UInt8 { usage }
    }

    static let modifiers: [(UInt8, String, String)] = [
        (0xE0, "Left Ctrl", "左 Ctrl"), (0xE1, "Left Shift", "左 Shift"),
        (0xE2, "Left Alt", "左 Alt"), (0xE3, "Left Win", "左 Win"),
        (0xE4, "Right Ctrl", "右 Ctrl"), (0xE5, "Right Shift", "右 Shift"),
        (0xE6, "Right Alt", "右 Alt"), (0xE7, "Right Win", "右 Win")
    ]

    private static func row(_ labels: [(UInt8, String)], y: Double, start: Double = 0,
                            widths: [Double]? = nil) -> [Key] {
        var x = start
        return labels.enumerated().map { i, item in
            let w = widths?[safe: i] ?? 1
            defer { x += w + 0.08 }
            return Key(usage: item.0, label: item.1, x: x, y: y, width: w)
        }
    }

    // The compact visual grid preserves the distinct function row, navigation block, and inverted arrows.
    static let ansiTKL: [Key] = {
        var result: [Key] = []
        var functionRow = row([(0x29,"Esc"),(0x3A,"F1"),(0x3B,"F2"),(0x3C,"F3"),(0x3D,"F4"),(0x3E,"F5"),(0x3F,"F6"),(0x40,"F7"),(0x41,"F8"),(0x42,"F9"),(0x43,"F10"),(0x44,"F11"),(0x45,"F12"),(0x46,"PrtSc"),(0x47,"ScrLk"),(0x48,"Pause")], y: 0)
        for index in functionRow.indices {
            let clustersPassed = (index > 0 ? 0.48 : 0) + (index > 4 ? 0.48 : 0)
                + (index > 8 ? 0.48 : 0) + (index > 12 ? 0.72 : 0)
            functionRow[index].x += clustersPassed
        }
        result += functionRow
        var numberRow = row([(0x35,"~"),(0x1E,"1"),(0x1F,"2"),(0x20,"3"),(0x21,"4"),(0x22,"5"),(0x23,"6"),(0x24,"7"),(0x25,"8"),(0x26,"9"),(0x27,"0"),(0x2D,"-"),(0x2E,"="),(0x2A,"⌫"),(0x49,"Ins"),(0x4A,"Home"),(0x4B,"PgUp")], y: 1, widths: [1,1,1,1,1,1,1,1,1,1,1,1,1,2,1,1,1])
        for index in 14..<numberRow.count { numberRow[index].x += 0.8 }
        result += numberRow
        var qwertyRow = row([(0x2B,"Tab"),(0x14,"Q"),(0x1A,"W"),(0x08,"E"),(0x15,"R"),(0x17,"T"),(0x1C,"Y"),(0x18,"U"),(0x0C,"I"),(0x12,"O"),(0x13,"P"),(0x2F,"["),(0x30,"]"),(0x31,"\\"),(0x4C,"Del"),(0x4D,"End"),(0x4E,"PgDn")], y: 2, widths: [1.5,1,1,1,1,1,1,1,1,1,1,1,1,1.5,1,1,1])
        for index in 14..<qwertyRow.count { qwertyRow[index].x += 0.8 }
        result += qwertyRow
        result += row([(0x39,"Caps"),(0x04,"A"),(0x16,"S"),(0x07,"D"),(0x09,"F"),(0x0A,"G"),(0x0B,"H"),(0x0D,"J"),(0x0E,"K"),(0x0F,"L"),(0x33,";"),(0x34,"'"),(0x28,"↵")], y: 3, widths: [1.75,1,1,1,1,1,1,1,1,1,1,1,2.25])
        let navColumn = numberRow[14].x
        let bottomRow = row([(0xE0,"Ctrl"),(0xE3,"Win"),(0xE2,"Alt"),(0x2C,"Space"),(0xE6,"Alt"),(0xE7,"Win"),(0x65,"Menu"),(0xE4,"Ctrl")],
                            y: 5, widths: [1.25,1.25,1.25,6.25,1.25,1.25,1.25,1.25])
            + row([(0x50,"←"),(0x51,"↓"),(0x4F,"→")], y: 5, start: navColumn)
        let shiftRow = row([(0xE1,"Shift"),(0x1D,"Z"),(0x1B,"X"),(0x06,"C"),(0x19,"V"),(0x05,"B"),(0x11,"N"),(0x10,"M"),(0x36,","),(0x37,"."),(0x38,"/"),(0xE5,"Shift")],
                           y: 4, widths: [2.25,1,1,1,1,1,1,1,1,1,1,2.75])
            + row([(0x52,"↑")], y: 4, start: navColumn + 1.08)
        result += shiftRow
        result += bottomRow
        return result
    }()

    static var supportedUsages: Set<UInt8> { Set(ansiTKL.map(\.usage)).union(modifiers.map { $0.0 }) }
    static func isValidChord(_ chord: [UInt8]) -> Bool {
        guard !chord.isEmpty, Set(chord).count == chord.count,
              chord.allSatisfy(supportedUsages.contains) else { return false }
        let modifiersInOrder = chord.filter { $0 >= 0xE0 && $0 <= 0xE7 }
        return chord == modifiersInOrder + chord.filter { !($0 >= 0xE0 && $0 <= 0xE7) }
    }
    static func title(for usage: UInt8, chinese: Bool) -> String {
        if let m = modifiers.first(where: { $0.0 == usage }) { return chinese ? m.2 : m.1 }
        return ansiTKL.first(where: { $0.usage == usage })?.label ?? String(format: "0x%02X", usage)
    }
}

private extension Array {
    subscript(safe index: Int) -> Element? { indices.contains(index) ? self[index] : nil }
}
