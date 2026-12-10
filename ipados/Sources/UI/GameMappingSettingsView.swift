import SwiftUI

struct GameMappingSettingsView: View {
    @Binding var profiles: GameMappingProfiles
    @Binding var isEnabled: Bool
    @Binding var touchClickEnabled: Bool
    let chinese: Bool
    let mouseNeedsHostUpdate: Bool
    let arrange: () -> Void

    private enum Editor: Identifiable {
        case button(String?), direction(Int)
        var id: String {
            switch self {
            case let .button(id): "button:\(id ?? "new")"
            case let .direction(direction): "direction:\(direction)"
            }
        }
    }
    private enum NameAction: String, Identifiable {
        case duplicate, rename
        var id: Self { self }
    }

    @State private var editor: Editor?
    @State private var nameAction: NameAction?
    @State private var confirmReset = false
    @AppStorage(GameSwipeSensitivity.storageKey)
    private var swipeSensitivityPercentage = GameSwipeSensitivity.defaultPercentage

    private var current: GameMappingLayout { profiles.activeLayout }
    private var actions: [GameMappingControl] {
        current.controls.filter { if case .stick = $0.kind { return false }; return true }
    }
    private func mutate(_ body: (inout GameMappingLayout) -> Void) {
        var revised = profiles.activeLayout
        body(&revised)
        profiles.activeLayout = revised
    }

    var body: some View {
        Form {
            Section {
                Toggle(chinese ? "触控点击" : "Touch Click", isOn: $touchClickEnabled)
            } footer: {
                Text(chinese ? "开启后，轻点画面会单击。关闭后，轻点不会移动指针或单击。滑动始终按手指或 Apple Pencil 的移动距离控制视角。" :
                     "When enabled, tapping the game view clicks. When disabled, taps leave the pointer in place. Drag with a finger or Apple Pencil to move the camera using relative mouse input.")
                if mouseNeedsHostUpdate {
                    Text(chinese ? "请更新 Windows 主机以使用相对滑动和完整的五键鼠标映射。" :
                         "Update the Windows host to use relative swipes and all five mouse mappings.")
                }
            }
            swipeSensitivitySection
            presetsSection
            Section {
                Button(action: arrange) {
                    Label(chinese ? "拖动调整游戏按键位置" : "Arrange Game Controls", systemImage: "arrow.up.and.down.and.arrow.left.and.right")
                }.disabled(!isEnabled)
                LabeledContent(chinese ? "整体不透明度" : "Overall Opacity", value: current.buttonOpacity.formatted(.percent.precision(.fractionLength(0))))
                Slider(value: Binding(get: { current.buttonOpacity },
                                      set: { value in mutate { $0.buttonOpacity = value } }), in: 0.1...1, step: 0.01)
            } footer: {
                Text(chinese ? "可以先配置方案；启用后即可在画面上拖动按键。" : "Configure a preset first, then enable it to arrange controls on screen.")
            }
            stickSection
            actionsSection
            Section {
                Button(role: .destructive) { confirmReset = true } label: {
                    Label(chinese ? "将当前方案重置为默认布局" : "Reset Current Preset", systemImage: "arrow.counterclockwise")
                }
            }
        }
        .navigationTitle(chinese ? "游戏按键映射" : "Game Control Mapping")
        .navigationBarTitleDisplayMode(.inline)
        .fullScreenCover(item: $editor, content: editorSheet)
        .sheet(item: $nameAction, content: presetNameSheet)
        .alert(chinese ? "重置当前布局？" : "Reset this layout?", isPresented: $confirmReset) {
            Button(chinese ? "取消" : "Cancel", role: .cancel) { }
            Button(chinese ? "重置" : "Reset", role: .destructive) { profiles.activeLayout = .defaults }
        } message: {
            Text(chinese ? "此方案中的按键和位置会恢复默认值，其他方案不受影响。" : "This preset’s buttons and positions will be reset. Other presets will not change.")
        }
    }

    private var swipeSensitivitySection: some View {
        Section {
            Stepper(value: Binding(
                get: { GameSwipeSensitivity.clamped(swipeSensitivityPercentage) },
                set: { swipeSensitivityPercentage = GameSwipeSensitivity.clamped($0) }
            ), in: GameSwipeSensitivity.percentageRange) {
                LabeledContent(chinese ? "滑动灵敏度" : "Swipe Sensitivity",
                               value: "\(GameSwipeSensitivity.clamped(swipeSensitivityPercentage))%")
            }
            .accessibilityValue("\(GameSwipeSensitivity.clamped(swipeSensitivityPercentage))%")
            Slider(value: Binding(
                get: { Double(GameSwipeSensitivity.clamped(swipeSensitivityPercentage)) },
                set: { swipeSensitivityPercentage = GameSwipeSensitivity.clamped(Int($0.rounded())) }
            ), in: Double(GameSwipeSensitivity.percentageRange.lowerBound)...Double(GameSwipeSensitivity.percentageRange.upperBound), step: 1)
            .accessibilityLabel(chinese ? "游戏滑动灵敏度" : "Game Swipe Sensitivity")
            .accessibilityValue("\(GameSwipeSensitivity.clamped(swipeSensitivityPercentage))%")
        } header: {
            Text(chinese ? "视角滑动" : "Camera Swipe")
        } footer: {
            Text(chinese ? "调整手指或 Apple Pencil 滑动时的视角移动幅度。100% 为默认值；可在 25%–400% 间按 1% 微调。" :
                 "Adjust camera movement while dragging with a finger or Apple Pencil. 100% is the default; fine tune from 25% to 400% in 1% steps.")
        }
    }

    private var presetsSection: some View {
        Section {
            Picker(chinese ? "当前方案" : "Current Preset", selection: Binding(get: { profiles.selectedID }, set: { id in profiles.select(id) })) {
                ForEach(profiles.presets, id: \.id) { preset in Text(preset.name).tag(preset.id) }
            }
            Button { nameAction = .duplicate } label: {
                Label(chinese ? "另存为新方案" : "Save as New Preset", systemImage: "square.on.square")
            }
            Button { nameAction = .rename } label: {
                Label(chinese ? "重命名当前方案" : "Rename Current Preset", systemImage: "pencil")
            }
        } header: {
            Text(chinese ? "布局方案" : "Layout Presets")
        } footer: {
            Text(chinese ? "修改自动保存到当前方案。「另存为」会复制当前按键和位置，并切换到新方案。" :
                 "Edits are saved to the active preset. Save as New Preset copies its controls and positions, then selects the copy.")
        }
    }

    private var stickSection: some View {
        Section {
            ForEach(0..<4, id: \.self) { index in
                let usage = current.movementUsages.indices.contains(index) ? current.movementUsages[index] : 0
                Button { editor = .direction(index) } label: {
                    HStack {
                        Label(directionTitle(index), systemImage: ["arrow.up", "arrow.left", "arrow.down", "arrow.right"][index])
                        Spacer()
                        Text(directionMappingName(usage))
                            .foregroundStyle(.secondary)
                        Image(systemName: "chevron.right").font(.caption).foregroundStyle(.tertiary)
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
            }
        } header: {
            Label(chinese ? "固定摇杆" : "Fixed Joystick", systemImage: "gamecontroller")
        } footer: {
            Text(chinese ? "每套方案保留一个摇杆，不能删除。横版游戏可将上、下分别设为「无」。" :
                 "Every preset keeps one joystick. For a side-scroller, you can set Up and Down to None.")
        }
    }

    private var actionsSection: some View {
        Section {
            ForEach(actions) { button in
                Button { editor = .button(button.id) } label: {
                    HStack(spacing: 12) {
                        Image(systemName: icon(button.kind)).foregroundStyle(.tint)
                        VStack(alignment: .leading, spacing: 3) {
                            Text(button.label.isEmpty ? mappingTitle(button.kind) : button.label).font(.headline)
                            Text("\(mappingTitle(button.kind)) · \(Int(button.size)) pt · \(button.opacity.formatted(.percent.precision(.fractionLength(0))))")
                                .font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer()
                        Image(systemName: "chevron.right").font(.caption.weight(.semibold)).foregroundStyle(.tertiary)
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .swipeActions(allowsFullSwipe: false) { removeAction(button.id) }
                .contextMenu { removeAction(button.id) }
            }
            Button { editor = .button(nil) } label: {
                Label(chinese ? "添加游戏按键" : "Add Game Button", systemImage: "plus.circle.fill").font(.headline)
            }
        } header: { Text(chinese ? "游戏按键" : "Game Buttons") }
    }

    private func removeAction(_ id: String) -> some View {
        Button(role: .destructive) { mutate { $0.removeButton(id: id) } } label: {
            Label(chinese ? "删除按键" : "Delete Button", systemImage: "trash")
        }
    }

    private func directionMappingName(_ code: UInt8) -> String {
        if code == 0 { return chinese ? "无" : "None" }
        if let ordinal = GameMappingLayout.directionMouse(code), let button = GameMouseButton(rawValue: ordinal) {
            return button.title(chinese)
        }
        return VirtualKeyboardKey.title(for: code, chinese: chinese)
    }

    private func directionTitle(_ index: Int) -> String {
        (chinese ? ["上", "左", "下", "右"] : ["Up", "Left", "Down", "Right"])[index]
    }
    private func icon(_ kind: GameMappingControl.Kind) -> String {
        switch kind { case .mouse: "computermouse"; case .key: "keyboard"; case .stick: "gamecontroller" }
    }
    private func mappingTitle(_ kind: GameMappingControl.Kind) -> String {
        switch kind {
        case .stick: return chinese ? "摇杆" : "Joystick"
        case let .mouse(value): return GameMouseButton(rawValue: value)?.title(chinese) ?? (chinese ? "鼠标" : "Mouse")
        case let .key(keys): return keys.map { VirtualKeyboardKey.title(for: $0, chinese: chinese) }.joined(separator: " + ")
        }
    }

    @ViewBuilder private func editorSheet(_ item: Editor) -> some View {
        switch item {
        case let .direction(index):
            if current.movementUsages.indices.contains(index) {
                GameDirectionKeyEditor(title: (chinese ? "摇杆方向：" : "Stick: ") + directionTitle(index),
                                       chinese: chinese, current: current.movementUsages[index]) { usage in
                    mutate { if $0.movementUsages.indices.contains(index) { $0.movementUsages[index] = usage } }
                }
            }
        case let .button(id):
            GameActionButtonEditor(control: actions.first { $0.id == id }, chinese: chinese) { draft in
                mutate { layout in
                    let index: Int
                    if let id {
                        guard let found = layout.controls.firstIndex(where: { $0.id == id }) else { return }
                        if case .stick = layout.controls[found].kind { return }
                        index = found
                    } else {
                        let count = layout.controls.count
                        layout.addButton(kind: draft.kind, label: draft.label)
                        guard layout.controls.count > count else { return }
                        index = layout.controls.count - 1
                    }
                    layout.controls[index].kind = draft.kind
                    layout.controls[index].label = draft.label
                    layout.controls[index].size = draft.size
                    layout.controls[index].cornerRadius = draft.corner
                    layout.controls[index].opacity = draft.opacity
                }
            }
        }
    }

    private func presetNameSheet(_ action: NameAction) -> some View {
        let rename = action == .rename
        let name = profiles.presets.first { $0.id == profiles.selectedID }?.name ?? ""
        return GamePresetNameEditor(chinese: chinese, rename: rename, initial: rename ? name : "",
            permitted: { profiles.canUseName($0, excluding: rename ? profiles.selectedID : nil) },
            save: { value in if rename { profiles.renameActive(to: value) } else { profiles.duplicateActive(named: value) } })
    }
}

private struct GamePresetNameEditor: View {
    @Environment(\.dismiss) private var dismiss
    @FocusState private var focused: Bool
    let chinese: Bool
    let rename: Bool
    let permitted: (String) -> Bool
    let save: (String) -> Void
    @State private var name: String

    init(chinese: Bool, rename: Bool, initial: String, permitted: @escaping (String) -> Bool, save: @escaping (String) -> Void) {
        self.chinese = chinese; self.rename = rename; self.permitted = permitted; self.save = save
        _name = State(initialValue: initial)
    }

    private var trimmed: String { name.trimmingCharacters(in: .whitespacesAndNewlines) }
    private var valid: Bool { !trimmed.isEmpty && trimmed.count <= 64 && permitted(trimmed) }
    private func commit() { guard valid else { return }; save(trimmed); dismiss() }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField(chinese ? "方案名称" : "Preset name", text: $name)
                        .focused($focused).submitLabel(.done).onSubmit(commit)
                } footer: {
                    Text(chinese ? "输入不重复的名称，最多 64 个字符。" : "Choose a unique name of up to 64 characters.")
                }
            }
            .navigationTitle(rename ? (chinese ? "重命名方案" : "Rename Preset") : (chinese ? "另存为新方案" : "New Preset"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(chinese ? "取消" : "Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) { Button(chinese ? "保存" : "Save", action: commit).disabled(!valid) }
            }
            .onAppear { focused = true }
        }
        .presentationDetents([.medium, .large])
    }
}
