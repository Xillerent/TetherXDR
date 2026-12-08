import SwiftUI

struct GameMappingSettingsView: View {
    @Environment(\.dismiss) private var dismiss
    @Binding var layout: GameMappingLayout
    let chinese: Bool
    let arrange: () -> Void

    var body: some View {
        Form {
            Section {
                LabeledContent(chinese ? "整体不透明度" : "Overall Opacity", value: layout.buttonOpacity.formatted(.percent.precision(.fractionLength(0))))
                Slider(value: $layout.buttonOpacity, in: 0.1...1)
                Button(action: arrange) {
                    Label(chinese ? "拖动调整游戏按键位置" : "Arrange Game Controls", systemImage: "arrow.up.and.down.and.arrow.left.and.right")
                }
                Button(chinese ? "恢复游戏布局默认值" : "Reset Game Profile", systemImage: "arrow.counterclockwise", role: .destructive) {
                    layout = .defaults
                }
            } footer: {
                Text(chinese ? "移动摇杆或按键；各按键还可单独调整大小、不透明度和映射。" : "Drag the stick and buttons. Each action also has its own size, opacity, and mapping.")
            }
            Section(chinese ? "摇杆方向按键" : "Stick Direction Keys") {
                ForEach(0..<4, id: \.self) { index in
                    Picker(directionTitle(index), selection: movementBinding(index)) {
                        ForEach(VirtualKeyboardKey.ansiTKL.filter { $0.usage < 0xE0 }) { key in
                            Text(key.label).tag(Int(key.usage))
                        }
                    }
                }
            }
            Section(chinese ? "游戏按键" : "Game Actions") {
                ForEach($layout.controls) { $control in
                    VStack(alignment: .leading, spacing: 8) {
                        HStack {
                            TextField(chinese ? "标题" : "Label", text: $control.label)
                            Spacer()
                            Text(control.id).font(.caption2).foregroundStyle(.secondary)
                        }
                        if !isStick(control.kind) {
                            Picker(chinese ? "映射类型" : "Mapping", selection: mappingBinding(for: $control)) {
                                Text(chinese ? "键盘" : "Keyboard").tag(0)
                                Text(chinese ? "鼠标左键" : "Mouse Left").tag(1)
                                Text(chinese ? "鼠标右键" : "Mouse Right").tag(2)
                                Text(chinese ? "鼠标中键" : "Mouse Middle").tag(3)
                            }
                            .pickerStyle(.segmented)
                            if case let .key(usages) = control.kind {
                                ForEach(0..<usages.count, id: \.self) { index in
                                    Picker(usages.count > 1 ? (chinese ? "组合键 \(index + 1)" : "Chord key \(index + 1)") : (chinese ? "按键" : "Key"),
                                           selection: keyBinding(for: $control, index: index)) {
                                        ForEach(allKeys) { key in
                                            let modifiersCanContinue = usages.prefix(index).allSatisfy { $0 >= 0xE0 }
                                            let modifierAllowed = index == 0 || modifiersCanContinue
                                            if (key.usage < 0xE0 || modifierAllowed) &&
                                                (key.usage == usages[index] || !usages.contains(key.usage)) {
                                                Text(key.label).tag(Int(key.usage))
                                            }
                                        }
                                    }
                                }
                                HStack {
                                    if usages.count < 3 {
                                        Button(chinese ? "添加组合键" : "Add Chord Key") { control.kind = .key(usages + [0x04]) }
                                    }
                                    if usages.count > 1 {
                                        Button(chinese ? "移除末尾按键" : "Remove Last Key", role: .destructive) {
                                            control.kind = .key(Array(usages.dropLast()))
                                        }
                                    }
                                }
                            }
                            if let standard = GameMappingControl.defaults.first(where: { $0.id == control.id }) {
                                Button(chinese ? "恢复此按键默认值" : "Reset This Action", systemImage: "arrow.counterclockwise", role: .destructive) {
                                    control = standard
                                }
                            }
                        } else {
                            let directions = layout.movementUsages.map { VirtualKeyboardKey.title(for: $0, chinese: chinese) }.joined(separator: " · ")
                            Text(chinese ? "八方向摇杆：\(directions)" : "Eight-way stick: \(directions)")
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        LabeledContent(chinese ? "大小" : "Size", value: "\(Int(control.size)) pt")
                        Slider(value: $control.size, in: 44...160, step: 1)
                        LabeledContent(chinese ? "不透明度" : "Opacity", value: control.opacity.formatted(.percent.precision(.fractionLength(0))))
                        Slider(value: $control.opacity, in: 0.1...1, step: 0.01)
                    }
                    .padding(.vertical, 5)
                }
            }
        }
        .navigationTitle(chinese ? "游戏按键映射" : "Game Control Mapping")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .topBarTrailing) {
                Button(chinese ? "完成" : "Done") { dismiss() }
            }
        }
    }

    private func directionTitle(_ index: Int) -> String {
        let labels = chinese ? ["上", "左", "下", "右"] : ["Up", "Left", "Down", "Right"]
        return labels[index]
    }

    private var allKeys: [VirtualKeyboardKey.Key] {
        VirtualKeyboardKey.ansiTKL.filter { $0.usage < 0xE0 } + VirtualKeyboardKey.modifiers.map {
            VirtualKeyboardKey.Key(usage: $0.0, label: chinese ? $0.2 : $0.1, x: 0, y: 0)
        }
    }

    private func movementBinding(_ index: Int) -> Binding<Int> {
        Binding(get: { Int(layout.movementUsages[index]) }, set: { layout.movementUsages[index] = UInt8($0) })
    }

    private func isStick(_ kind: GameMappingControl.Kind) -> Bool { if case .stick = kind { return true }; return false }

    private func mappingBinding(for control: Binding<GameMappingControl>) -> Binding<Int> {
        Binding(get: {
            switch control.wrappedValue.kind { case .mouse(1): 1; case .mouse(2): 2; case .mouse(3): 3; default: 0 }
        }, set: { value in
            switch value {
            case 1: control.wrappedValue.kind = .mouse(1)
            case 2: control.wrappedValue.kind = .mouse(2)
            case 3: control.wrappedValue.kind = .mouse(3)
            default: control.wrappedValue.kind = .key([0x04])
            }
        })
    }

    private func keyBinding(for control: Binding<GameMappingControl>, index: Int) -> Binding<Int> {
        Binding(get: {
            if case let .key(usages) = control.wrappedValue.kind, usages.indices.contains(index) { return Int(usages[index]) }
            return 0x04
        }, set: { value in
            guard case var .key(usages) = control.wrappedValue.kind, usages.indices.contains(index) else { return }
            usages[index] = UInt8(value)
            control.wrappedValue.kind = .key(usages)
        })
    }
}
