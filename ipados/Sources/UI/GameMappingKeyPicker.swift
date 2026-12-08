import SwiftUI

/// Uses the same physical HID key positions as the virtual keyboard editor.
private struct GameKeyBoard: View {
    let chinese: Bool
    let selected: Set<UInt8>
    let mouse: UInt8?
    let pickKey: (UInt8) -> Void
    var pickMouse: ((UInt8) -> Void)? = nil

    var body: some View {
        GeometryReader { geometry in
            let positions = VirtualKeyboardKey.ansiTKL
            let extent = positions.map { $0.x + $0.width }.max() ?? 20
            let reserved: CGFloat = pickMouse == nil ? 0 : 152
            let unit = max(40, (geometry.size.width - reserved) / CGFloat(extent))
            // Keep the five mouse choices visible even in portrait or Split View.
            // Only the physical keyboard scrolls when its key targets would become too small.
            HStack(alignment: .top, spacing: 12) {
                ScrollView(.horizontal) {
                    ZStack(alignment: .topLeading) {
                        ForEach(positions) { key in
                            Button { pickKey(key.usage) } label: {
                                Text(key.label)
                                    .font(.system(size: 14, weight: .semibold, design: .rounded))
                                    .minimumScaleFactor(0.55).lineLimit(1)
                                    .frame(width: CGFloat(key.width) * unit - 3, height: 41)
                                    .background(selected.contains(key.usage) ? Color.accentColor : Color(uiColor: .secondarySystemGroupedBackground),
                                                in: RoundedRectangle(cornerRadius: 7))
                                    .foregroundStyle(selected.contains(key.usage) ? Color.white : Color.primary)
                                    .overlay(RoundedRectangle(cornerRadius: 7).strokeBorder(.primary.opacity(0.12)))
                            }
                            .buttonStyle(.plain)
                            .accessibilityLabel(VirtualKeyboardKey.title(for: key.usage, chinese: chinese))
                            .accessibilityAddTraits(selected.contains(key.usage) ? .isSelected : [])
                            .position(x: (CGFloat(key.x) + CGFloat(key.width) / 2) * unit, y: CGFloat(key.y) * 46 + 23)
                        }
                    }
                    .frame(width: CGFloat(extent) * unit, height: 276)
                }
                if let pickMouse {
                        VStack(spacing: 5) {
                            ForEach(GameMouseButton.allCases) { item in
                                let active = mouse == item.rawValue
                                Button { pickMouse(item.rawValue) } label: {
                                    HStack {
                                        Image(systemName: "computermouse")
                                        Text(item.title(chinese)).font(.subheadline.weight(.semibold))
                                    }
                                    .frame(width: 136, height: 41)
                                    .background(active ? Color.accentColor : Color(uiColor: .secondarySystemGroupedBackground),
                                                in: RoundedRectangle(cornerRadius: 8))
                                    .foregroundStyle(active ? Color.white : Color.primary)
                                    .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(.primary.opacity(0.12)))
                                }
                                .buttonStyle(.plain)
                                .accessibilityAddTraits(active ? .isSelected : [])
                            }
                        }
                        .padding(.top, 2)
                }
            }
            .frame(width: geometry.size.width, alignment: .leading)
        }
        .frame(height: 282)
    }
}

enum GameMouseButton: UInt8, CaseIterable, Identifiable {
    case left = 1, right, middle, side1, side2
    var id: Self { self }
    func title(_ chinese: Bool) -> String {
        switch self {
        case .left: chinese ? "鼠标左键" : "Left click"
        case .right: chinese ? "鼠标右键" : "Right click"
        case .middle: chinese ? "鼠标中键" : "Middle click"
        case .side1: chinese ? "侧键 1（X1）" : "Side 1 (X1)"
        case .side2: chinese ? "侧键 2（X2）" : "Side 2 (X2)"
        }
    }
}

struct GameDirectionKeyEditor: View {
    @Environment(\.dismiss) private var dismiss
    let title: String
    let chinese: Bool
    let current: UInt8
    let save: (UInt8) -> Void

    private func choose(_ usage: UInt8) { save(usage); dismiss() }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 18) {
                    Text(chinese ? "点选一个键盘键或鼠标键；选择「无」可停用这个方向。" : "Choose a keyboard or mouse button, or select None to disable this direction.")
                        .font(.headline)
                    Button { choose(0) } label: {
                        Label(chinese ? "无" : "None", systemImage: current == 0 ? "checkmark.circle.fill" : "circle")
                    }
                    .buttonStyle(.bordered)
                    let mouse = GameMappingLayout.directionMouse(current)
                    GameKeyBoard(chinese: chinese, selected: current != 0 && mouse == nil ? [current] : [],
                                 mouse: mouse, pickKey: choose,
                                 pickMouse: { ordinal in choose(GameMappingLayout.mouseDirection(ordinal)) })
                }
                .frame(maxWidth: 1250, alignment: .leading)
                .padding()
                .frame(maxWidth: .infinity)
            }
            .background(Color(uiColor: .systemGroupedBackground))
            .navigationTitle(title).navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(chinese ? "取消" : "Cancel") { dismiss() }
                }
            }
        }
    }
}

struct GameActionButtonEditor: View {
    struct Draft {
        var kind: GameMappingControl.Kind
        var label: String
        var size: Double
        var corner: Double
        var opacity: Double
    }

    @Environment(\.dismiss) private var dismiss
    let chinese: Bool
    let isNew: Bool
    let save: (Draft) -> Void
    @State private var keys: Set<UInt8>
    @State private var mouse: UInt8?
    @State private var chord: Bool
    @State private var title: String
    @State private var size: Double
    @State private var corner: Double
    @State private var opacity: Double

    init(control: GameMappingControl?, chinese: Bool, save: @escaping (Draft) -> Void) {
        self.chinese = chinese; isNew = control == nil; self.save = save
        let usages: [UInt8]
        let button: UInt8?
        switch control?.kind {
        case let .key(values)?: usages = values; button = nil
        case let .mouse(id)?: usages = []; button = id
        default: usages = []; button = nil
        }
        _keys = State(initialValue: Set(usages)); _mouse = State(initialValue: button)
        _chord = State(initialValue: usages.count > 1); _title = State(initialValue: control?.label ?? "")
        _size = State(initialValue: control?.size ?? 64); _corner = State(initialValue: control?.cornerRadius ?? 16)
        _opacity = State(initialValue: control?.opacity ?? 1)
    }

    private var orderedKeys: [UInt8] {
        let mods = VirtualKeyboardKey.modifiers.map { $0.0 }.filter(keys.contains)
        return mods + VirtualKeyboardKey.ansiTKL.map(\.usage).filter { keys.contains($0) && !mods.contains($0) }
    }
    private var kind: GameMappingControl.Kind? {
        if let mouse, GameMouseButton(rawValue: mouse) != nil { return .mouse(mouse) }
        guard VirtualKeyboardKey.isValidChord(orderedKeys) else { return nil }
        return .key(orderedKeys)
    }
    private var bindingName: String {
        if let mouse, let button = GameMouseButton(rawValue: mouse) { return button.title(chinese) }
        return orderedKeys.map { VirtualKeyboardKey.title(for: $0, chinese: chinese) }.joined(separator: " + ")
    }
    private var displayName: String {
        let trimmed = title.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? bindingName : trimmed
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 18) {
                    Picker(chinese ? "按键模式" : "Selection Mode", selection: $chord) {
                        Text(chinese ? "单键" : "Single Key").tag(false)
                        Text(chinese ? "组合键" : "Key Chord").tag(true)
                    }
                    .pickerStyle(.segmented)
                    .onChange(of: chord) { _, on in
                        if on { mouse = nil }
                        if !on, orderedKeys.count > 1, let last = orderedKeys.last { keys = [last] }
                    }
                    Text(chinese ? "87 键键盘与鼠标" : "87-Key Keyboard & Mouse").font(.headline)
                    GameKeyBoard(chinese: chinese, selected: keys, mouse: mouse,
                        pickKey: { key in
                            mouse = nil
                            if chord {
                                if keys.contains(key) { keys.remove(key) } else { keys.insert(key) }
                            } else { keys = [key] }
                        },
                        pickMouse: { id in keys.removeAll(); chord = false; mouse = id })
                    LabeledContent(chinese ? "当前映射" : "Mapping", value: bindingName.isEmpty ? (chinese ? "未选择" : "Not selected") : bindingName)
                    Divider()
                    Text(chinese ? "屏幕按键外观" : "On-Screen Button").font(.headline)
                    TextField(chinese ? "显示名称（留空使用键名）" : "Display name (blank uses key name)", text: $title)
                        .textFieldStyle(.roundedBorder)
                    HStack(alignment: .center, spacing: 18) {
                        RoundedRectangle(cornerRadius: CGFloat(min(corner, size / 2)), style: .continuous)
                            .fill(.tint).frame(width: CGFloat(size), height: CGFloat(size))
                            .overlay { Text(displayName).font(.caption.bold()).foregroundStyle(.white).padding(4).lineLimit(2).minimumScaleFactor(0.55) }
                            .opacity(opacity)
                            .frame(width: 164, height: 164)
                            .accessibilityHidden(true)
                        VStack(alignment: .leading, spacing: 6) {
                            LabeledContent(chinese ? "大小" : "Size", value: "\(Int(size)) pt")
                            Slider(value: $size, in: 44...160, step: 1)
                                .accessibilityLabel(chinese ? "大小" : "Size")
                            LabeledContent(chinese ? "圆角" : "Corner Radius", value: "\(Int(corner)) pt")
                            Slider(value: $corner, in: 0...80, step: 1)
                                .accessibilityLabel(chinese ? "圆角" : "Corner radius")
                            LabeledContent(chinese ? "不透明度" : "Opacity", value: opacity.formatted(.percent.precision(.fractionLength(0))))
                            Slider(value: $opacity, in: 0.1...1, step: 0.01)
                                .accessibilityLabel(chinese ? "不透明度" : "Opacity")
                        }
                    }
                }
                .frame(maxWidth: 1250, alignment: .leading)
                .padding().frame(maxWidth: .infinity)
            }
            .background(Color(uiColor: .systemGroupedBackground))
            .navigationTitle(isNew ? (chinese ? "添加游戏按键" : "Add Game Button") : (chinese ? "编辑游戏按键" : "Edit Game Button"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(chinese ? "取消" : "Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button(chinese ? "保存" : "Save") {
                        guard let kind else { return }
                        save(.init(kind: kind, label: displayName, size: size, corner: corner, opacity: opacity))
                        dismiss()
                    }
                    .disabled(kind == nil)
                }
            }
        }
    }
}