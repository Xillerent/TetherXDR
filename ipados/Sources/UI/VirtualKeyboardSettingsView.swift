import SwiftUI

/// Navigation destination for managing floating keys.
struct VirtualKeyboardSettingsView: View {
    @Binding var layout: VirtualKeyboardLayout
    let chinese: Bool
    let editButton: (UUID?) -> Void
    let arrangeButtons: () -> Void
    @State private var isSelecting = false
    @State private var selectedIDs: Set<UUID> = []

    var body: some View {
        Form {
            keySettings
            Section {
                VStack(alignment: .leading, spacing: 10) {
                    let title = chinese ? "按键不透明度" : "Key Opacity"
                    LabeledContent(title, value: layout.buttonOpacity.formatted(.percent.precision(.fractionLength(0))))
                    Slider(value: $layout.buttonOpacity, in: VirtualKeyboardLayout.buttonOpacityRange, step: 0.01) {
                        Text(title)
                    }
                }
                .padding(.vertical, 5)
                if layout.isEnabled && layout.buttons.contains(where: { !$0.isHidden }) {
                    Button(action: arrangeButtons) {
                        Label(chinese ? "调整按键浮窗" : "Arrange Floating Keys", systemImage: "arrow.up.and.down.and.arrow.left.and.right")
                            .padding(.vertical, 5)
                    }
                }
            } footer: {
                if layout.isEnabled && layout.buttons.contains(where: { !$0.isHidden }) {
                    Text(chinese ? "拖动浮窗移动，双指捏合调整大小。" : "Drag to move a key. Pinch to resize it.")
                }
            }
        }
        .navigationTitle(chinese ? "虚拟键盘映射" : "Virtual Keyboard Mapping")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            if isSelecting {
                ToolbarItem(placement: .topBarTrailing) { selectionActions }
            }
            ToolbarItem(placement: .topBarTrailing) {
                Button(isSelecting ? (chinese ? "完成" : "Done") : (chinese ? "选择" : "Select")) {
                    isSelecting.toggle()
                    selectedIDs.removeAll()
                }
                .disabled(!isSelecting && layout.buttons.isEmpty)
            }
        }
    }

    private var keySettings: some View {
        Section {
            Toggle(chinese ? "启用虚拟键盘" : "Enable Virtual Keyboard", isOn: $layout.isEnabled)
            if layout.buttons.isEmpty {
                ContentUnavailableView(chinese ? "还没有浮动按键" : "No Floating Buttons",
                                       systemImage: "keyboard",
                                       description: Text(chinese ? "添加按键或组合键作为浮动按钮。" : "Add keys or chords as floating buttons."))
                    .frame(minHeight: 110)
            } else {
                ForEach(layout.buttons) { button in
                    Button {
                        if isSelecting {
                            if !selectedIDs.insert(button.id).inserted { selectedIDs.remove(button.id) }
                        } else {
                            editButton(button.id)
                        }
                    } label: {
                        HStack(spacing: 12) {
                            if isSelecting {
                                Image(systemName: selectedIDs.contains(button.id) ? "checkmark.circle.fill" : "circle")
                                    .font(.title3).foregroundStyle(selectedIDs.contains(button.id) ? Color.accentColor : Color.secondary)
                            } else {
                                Image(systemName: "circle.grid.2x2.fill").font(.title3)
                                    .foregroundStyle(button.isHidden ? Color.secondary : Color.accentColor)
                            }
                            VStack(alignment: .leading, spacing: 3) {
                                Text(button.title(chinese: chinese)).font(.headline)
                                Text(chinese ? "\(Int(button.size * button.widthScale)) × \(Int(button.size * button.heightScale)) pt · 圆角 \(Int(button.cornerRadius))" : "\(Int(button.size * button.widthScale)) × \(Int(button.size * button.heightScale)) pt · Radius \(Int(button.cornerRadius))")
                                    .font(.caption).foregroundStyle(.secondary)
                            }
                            Spacer()
                            if button.isHidden {
                                Label(chinese ? "已隐藏" : "Hidden", systemImage: "eye.slash")
                                    .font(.caption).foregroundStyle(.secondary)
                            } else if !isSelecting {
                                Image(systemName: "chevron.right").font(.caption.weight(.semibold)).foregroundStyle(.tertiary)
                            }
                        }
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .foregroundStyle(button.isHidden ? .secondary : .primary)
                    .swipeActions(allowsFullSwipe: false) {
                        Button(role: .destructive) { remove(button.id) } label: {
                            Label(chinese ? "删除" : "Delete", systemImage: "trash")
                        }
                        Button { setHidden(button.id, !button.isHidden) } label: {
                            Label(button.isHidden ? (chinese ? "恢复" : "Restore") : (chinese ? "隐藏" : "Hide"),
                                  systemImage: button.isHidden ? "eye" : "eye.slash")
                        }.tint(button.isHidden ? .blue : .orange)
                    }
                    .contextMenu {
                        Button { setHidden(button.id, !button.isHidden) } label: {
                            Label(button.isHidden ? (chinese ? "恢复" : "Restore") : (chinese ? "隐藏" : "Hide"),
                                  systemImage: button.isHidden ? "eye" : "eye.slash")
                        }
                        Button(role: .destructive) { remove(button.id) } label: {
                            Label(chinese ? "删除按键" : "Delete Button", systemImage: "trash")
                        }
                    }
                }
            }
            Button {
                editButton(nil)
            } label: {
                Label(chinese ? "添加浮动按键" : "Add Floating Button", systemImage: "plus.circle.fill")
                    .font(.headline)
            }
            .padding(.vertical, 4)
        } header: {
            Text(chinese ? "虚拟键盘映射" : "Virtual Keyboard Mapping")
        } footer: {
            Text(chinese
                 ? "按键可发送单个键或组合键。编辑时可分别选择左右修饰键；选中按键后，拖动按键主体可移动，拖动四角控制点可分别调整宽度和高度。"
                 : "Buttons can send a key or chord. Choose left and right modifiers separately. Select a key, drag its body to move it, or drag a corner handle to resize its width and height independently.")
        }
    }

    private var selectionActions: some View {
        Menu {
            Button(chinese ? "选择全部" : "Select All", systemImage: "checkmark.circle") {
                selectedIDs = Set(layout.buttons.map(\.id))
            }
            Button(chinese ? "隐藏所选" : "Hide Selected", systemImage: "eye.slash") { batchSetHidden(true) }
                .disabled(!layout.buttons.contains { selectedIDs.contains($0.id) && !$0.isHidden })
            Button(chinese ? "恢复所选" : "Restore Selected", systemImage: "eye") { batchSetHidden(false) }
                .disabled(!layout.buttons.contains { selectedIDs.contains($0.id) && $0.isHidden })
            Button(role: .destructive) { batchDelete() } label: {
                Label(chinese ? "删除所选" : "Delete Selected", systemImage: "trash")
            }
            .disabled(selectedIDs.isEmpty)
        } label: {
            Text(chinese ? "操作（\(selectedIDs.count)）" : "Actions (\(selectedIDs.count))")
        }
    }

    private func remove(_ id: UUID) {
        layout.buttons.removeAll { $0.id == id }
        selectedIDs.remove(id)
    }
    private func setHidden(_ id: UUID, _ hidden: Bool) {
        layout.setHidden(hidden, for: [id])
    }
    private func batchSetHidden(_ hidden: Bool) {
        layout.setHidden(hidden, for: selectedIDs)
    }
    private func batchDelete() {
        layout.buttons.removeAll { selectedIDs.contains($0.id) }
        selectedIDs.removeAll()
    }
}

struct VirtualKeyboardButtonEditor: View {
    private enum SelectionMode: String, CaseIterable, Identifiable {
        case single, chord
        var id: String { rawValue }
    }

    let layout: VirtualKeyboardLayout
    let buttonID: UUID?
    let chinese: Bool
    let onSave: (VirtualKeyboardLayout) -> Void
    let onCancel: () -> Void
    @State private var selected: Set<UInt8> = []
    @State private var selectionMode: SelectionMode = .single
    @State private var size: Double = VirtualKeyboardButtonMetrics.defaultSize
    @State private var cornerRadius: Double = 14
    @State private var label = ""
    @State private var initialized = false

    private var editingIndex: Int? { buttonID.flatMap { id in layout.buttons.firstIndex { $0.id == id } } }
    private var selectedUsageList: [UInt8] {
        let mods = VirtualKeyboardKey.modifiers.map { $0.0 }.filter(selected.contains)
        let keys = VirtualKeyboardKey.ansiTKL.map(\.usage).filter { selected.contains($0) && !mods.contains($0) }
        return mods + keys
    }
    private var canSave: Bool {
        VirtualKeyboardKey.isValidChord(selectedUsageList)
            && (selectionMode == .chord || selectedUsageList.count == 1)
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 22) {
                    VStack(alignment: .leading, spacing: 8) {
                        Text(chinese ? "选择一个键或组合键" : "Choose a Key or Chord").font(.title2.bold())
                        Text(chinese ? "单键只选择一个 HID 键；组合键可多选修饰键和目标键，也可仅发送修饰键。" : "Single Key selects one HID key. Chord supports multiple keys or modifier-only input.")
                            .foregroundStyle(.secondary)
                    }
                    Picker(chinese ? "映射类型" : "Mapping Type", selection: $selectionMode) {
                        Text(chinese ? "单键" : "Single Key").tag(SelectionMode.single)
                        Text(chinese ? "组合键" : "Chord").tag(SelectionMode.chord)
                    }
                    .pickerStyle(.segmented)
                    .onChange(of: selectionMode) { _, mode in
                        if mode == .single, selected.count > 1, let last = selectedUsageList.last {
                            selected = [last]
                        }
                    }
                    keyPicker
                    VStack(alignment: .leading, spacing: 10) {
                        Text(chinese ? "按钮外观" : "Button Appearance").font(.headline)
                        HStack {
                            Label(chinese ? "尺寸" : "Size", systemImage: "circle.dotted")
                            Spacer()
                            Text("\(Int(size)) pt").monospacedDigit().foregroundStyle(.secondary)
                        }
                        Slider(value: $size, in: VirtualKeyboardButtonMetrics.sizeRange, step: 4)
                        HStack {
                            Label(chinese ? "圆角" : "Corner Radius", systemImage: "square.cornerrounding")
                            Spacer()
                            Text("\(Int(cornerRadius)) pt · \(chinese ? "已选按键" : "Selected key")").monospacedDigit().foregroundStyle(.secondary)
                        }
                        Slider(value: $cornerRadius, in: VirtualKeyboardButtonMetrics.cornerRadiusRange, step: 2)
                        TextField(chinese ? "自定义标题（可选）" : "Custom Label (Optional)", text: $label)
                            .textFieldStyle(.roundedBorder)
                    }
                    .padding(16)
                    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20, style: .continuous))
                    if !selectedUsageList.isEmpty {
                        HStack(spacing: 8) {
                            Image(systemName: "command").foregroundStyle(.tint)
                            Text(selectedUsageList.map { VirtualKeyboardKey.title(for: $0, chinese: chinese) }.joined(separator: " + "))
                                .font(.headline)
                        }.padding(.horizontal, 4)
                    }
                }
                .padding(.horizontal, 20).padding(.top, 20).padding(.bottom, 32)
                .frame(maxWidth: 1000)
                .frame(maxWidth: .infinity)
            }
            .background(Color(uiColor: .systemGroupedBackground))
            .navigationTitle(chinese ? (buttonID == nil ? "添加按键" : "编辑按键") : (buttonID == nil ? "Add Button" : "Edit Button"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(chinese ? "取消" : "Cancel", action: onCancel) }
                ToolbarItem(placement: .confirmationAction) {
                    Button(chinese ? "保存" : "Save", action: save).fontWeight(.semibold)
                        .disabled(!canSave)
                }
            }
            .onAppear(perform: initialize)
        }
    }

    private var keyPicker: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text(chinese ? "修饰键（可多选）" : "Modifiers (Multi-select)").font(.headline)
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 112), spacing: 8)], spacing: 8) {
                ForEach(0..<VirtualKeyboardKey.modifiers.count, id: \.self) { index in
                    let item = VirtualKeyboardKey.modifiers[index]
                    keyTile(item.0, chinese ? item.2 : item.1, emphasized: selected.contains(item.0))
                }
            }
            Text(chinese ? "ANSI 87 键布局" : "ANSI 87-Key Layout").font(.headline).padding(.top, 4)
            GeometryReader { proxy in
                let widestExtent = VirtualKeyboardKey.ansiTKL.map { $0.x + $0.width }.max() ?? 18
                let canvasWidth = max(proxy.size.width, 760)
                let cell = canvasWidth / CGFloat(widestExtent)
                let rowHeight: CGFloat = 42
                ScrollView(.horizontal, showsIndicators: true) {
                    ZStack(alignment: .topLeading) {
                        ForEach(VirtualKeyboardKey.ansiTKL) { key in
                            let keyWidth = CGFloat(key.width)
                            Button { toggle(key.usage) } label: {
                                Text(key.label).font(.system(size: min(15, cell * 0.36), weight: .semibold, design: .rounded))
                                    .lineLimit(1).minimumScaleFactor(0.55)
                                    .frame(width: cell * keyWidth * 0.94, height: rowHeight * 0.78)
                                    .background(selected.contains(key.usage) ? Color.accentColor : Color(uiColor: .secondarySystemGroupedBackground), in: RoundedRectangle(cornerRadius: 7))
                                    .foregroundStyle(selected.contains(key.usage) ? Color.white : Color.primary)
                                    .overlay(RoundedRectangle(cornerRadius: 7).strokeBorder(.primary.opacity(0.07)))
                            }
                            .buttonStyle(.plain)
                            .position(x: (CGFloat(key.x) + keyWidth / 2) * cell,
                                      y: CGFloat(key.y) * rowHeight + rowHeight / 2)
                        }
                    }
                    .frame(width: canvasWidth, height: 6 * rowHeight, alignment: .topLeading)
                }
            }
            .frame(height: 6 * 42)
            Text(chinese ? "位置、尺寸和标题可稍后再次编辑。" : "Position, size, and label can be edited later.")
                .font(.caption).foregroundStyle(.secondary)
        }
        .padding(16)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20, style: .continuous))
    }

    private func keyTile(_ usage: UInt8, _ title: String, emphasized: Bool) -> some View {
        Button { toggle(usage) } label: {
            Text(title).font(.subheadline.weight(.semibold)).lineLimit(1).minimumScaleFactor(0.7)
                .frame(maxWidth: .infinity, minHeight: 42)
                .background(emphasized ? Color.accentColor : Color(uiColor: .secondarySystemGroupedBackground), in: RoundedRectangle(cornerRadius: 12))
                .foregroundStyle(emphasized ? Color.white : Color.primary)
        }.buttonStyle(.plain)
    }

    private func toggle(_ usage: UInt8) {
        if selected.contains(usage) {
            selected.remove(usage)
        } else if selectionMode == .single {
            selected = [usage]
        } else {
            selected.insert(usage)
        }
    }

    private func initialize() {
        guard !initialized else { return }; initialized = true
        if let index = editingIndex {
            let button = layout.buttons[index]
            selected = Set(button.usages); size = button.size; cornerRadius = button.cornerRadius; label = button.customLabel ?? ""
            selectionMode = button.usages.count > 1 ? .chord : .single
        }
    }

    private func save() {
        let usages = selectedUsageList
        guard canSave else { return }
        var revised = layout
        if let index = editingIndex {
            var button = revised.buttons[index]
            button.usages = usages; button.size = size; button.cornerRadius = cornerRadius; button.customLabel = label.isEmpty ? nil : label
            revised.buttons[index] = button
        } else {
            let position = revised.nextButtonPosition()
            revised.buttons.append(VirtualKeyboardButton(usages: usages,
                x: position.x, y: position.y, size: size,
                customLabel: label.isEmpty ? nil : label, cornerRadius: cornerRadius))
            revised.isEnabled = true
        }
        onSave(revised)
    }
}
