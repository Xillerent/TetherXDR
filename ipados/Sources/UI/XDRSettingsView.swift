import SwiftUI

struct XDRSettingsValues: Equatable {
    var appearance: XDRAppAppearance
    var pencilCursor: PencilCursorSettings
    var followsSystemGlass: Bool
    var glassTransparency: Float
    var hudVisible: Bool
    var hudMetrics: PerformanceHUDSettings
    var oledProtectEnabled: Bool
    var lightweightStreamOverlays: Bool
    var inputCaptureEnabled: Bool
    var palmRejectionEnabled: Bool
    var zbrushMaskEnabled: Bool
    var zBrushPressurePercent: Int
    var customGestureBindings: CustomGestureBindings
    var virtualKeyboardLayout: VirtualKeyboardLayout
}

struct XDRSettingsView: View {
    enum Action {
        case editHudPosition, editKeyboardPosition, requestKeyframe, switchLanguage, close
        case editKeyboardButton(UUID?, (VirtualKeyboardLayout) -> Void)
    }

    let chinese: Bool
    let keyboardNeedsHostUpdate: Bool
    @State var values: XDRSettingsValues
    @State private var globalPencilPressurePercent = GlobalPencilPressureSettings.load()
    let onChange: (XDRSettingsValues) -> Void
    let onAction: (Action) -> Void

    var body: some View {
        NavigationStack {
            Form {
                Section(text("外观", "Appearance")) {
                    Picker(text("外观", "Appearance"), selection: $values.appearance) {
                        ForEach(XDRAppAppearance.allCases) { appearance in
                            Text(appearance.title(chinese: chinese)).tag(appearance)
                        }
                    }
                    .pickerStyle(.segmented)
                }

                Section("Liquid Glass") {
                    option("跟随系统", "Follow System", isOn: $values.followsSystemGlass)
                    VStack(alignment: .leading, spacing: 12) {
                        LabeledContent(text("玻璃透明度", "Glass Transparency")) {
                            Text(values.followsSystemGlass
                                 ? text("系统", "System")
                                 : values.glassTransparency.formatted(.percent.precision(.fractionLength(0))))
                                .monospacedDigit()
                        }
                        Slider(value: $values.glassTransparency, in: 0...1) {
                            Text(text("玻璃透明度", "Glass Transparency"))
                        } minimumValueLabel: {
                            Image(systemName: "circle.lefthalf.filled").accessibilityHidden(true)
                        } maximumValueLabel: {
                            Image(systemName: "circle").accessibilityHidden(true)
                        }
                        .disabled(values.followsSystemGlass)
                    }
                    .padding(.vertical, 8)
                    option("串流时使用低开销浮层", "Lightweight Overlays While Streaming",
                           isOn: $values.lightweightStreamOverlays)
                }

                Section {
                    Toggle(isOn: $values.pencilCursor.isEnabled) {
                        Text(text("画笔光标", "Pencil Cursor"))
                    }
                    NavigationLink {
                        PencilCursorAdvancedSettingsView(settings: $values.pencilCursor, chinese: chinese)
                    } label: {
                        Label(text("高级光标设置", "Advanced Cursor Settings"), systemImage: "cursorarrow")
                    }
                    VStack(alignment: .leading, spacing: 12) {
                        LabeledContent(text("ZBrush 笔压强度", "ZBrush Pressure")) {
                            Text((Double(values.zBrushPressurePercent) / 100)
                                .formatted(.percent.precision(.fractionLength(0))))
                                .monospacedDigit()
                        }
                        Slider(value: zBrushPressure, in: zBrushPressureRange, step: 5) {
                            Text(text("ZBrush 笔压强度", "ZBrush Pressure"))
                        }
                    }
                    .padding(.vertical, 8)
                    Button(text("恢复默认 100%", "Reset to 100%")) {
                        values.zBrushPressurePercent = TxdrPenModifierFlags.defaultZBrushPressurePercent
                    }
                    .disabled(values.zBrushPressurePercent == TxdrPenModifierFlags.defaultZBrushPressurePercent)
                } header: {
                    Text("Apple Pencil")
                } footer: {
                    Text(text("应用于 Windows 版 ZBrush 的普通笔画。100% 为原始笔压。",
                              "Applies to regular strokes in ZBrush for Windows. 100% keeps the original pressure."))
                }

                GlobalPencilPressureSettingsView(percent: $globalPencilPressurePercent, chinese: chinese)

                Section(text("显示", "Display")) {
                    option("显示性能浮窗", "Show Performance HUD", isOn: $values.hudVisible)
                    NavigationLink {
                        PerformanceHUDSettingsView(selection: $values.hudMetrics, chinese: chinese)
                    } label: {
                        Label(text("自定义性能浮窗信息", "Customize Performance HUD"), systemImage: "list.bullet")
                    }
                    rowButton("自定义性能浮窗位置", "Customize HUD Position", icon: "arrow.up.and.down.and.arrow.left.and.right", action: .editHudPosition)
                    option("OLED 护屏", "OLED Care", isOn: $values.oledProtectEnabled)
                }

                Section {
                    ForEach(CustomGestureID.allCases) { gesture in
                        Toggle(isOn: gestureEnabled(gesture)) {
                            Text(gesture.title(chinese: chinese))
                        }
                        .padding(.vertical, 3)
                        Picker(text("操作", "Action"), selection: gestureAction(gesture)) {
                            ForEach(CustomGestureAction.allCases) { action in
                                Text(action.title(chinese: chinese)).tag(action)
                            }
                        }
                        .disabled(!values.customGestureBindings[gesture].isEnabled)
                    }
                } header: {
                    Text(text("自定义手势", "Custom Gestures"))
                } footer: {
                    Text(text("每种手势可独立启用并绑定本地操作。仅响应手指触摸；Apple Pencil 和触控板不受影响。关键帧操作需已连接主机；OLED 护屏可随时切换。",
                              "Enable and bind each gesture independently. Finger touch only; Apple Pencil and trackpads are unaffected. Keyframe requests require a host connection. OLED Care works at any time."))
                }

                Section {
                    option("Windows 输入转发", "Forward Windows Input", isOn: $values.inputCaptureEnabled)
                    option("ZBrush Ctrl + 笔遮罩", "ZBrush Ctrl + Pencil Mask", isOn: $values.zbrushMaskEnabled)
                    option("掌拒防误触", "Palm Rejection", isOn: $values.palmRejectionEnabled)
                } header: {
                    Text(text("输入", "Input"))
                } footer: {
                    Text(text("在 ZBrush 按住 Ctrl 再落笔可画遮罩。这段拖动使用鼠标兼容输入。",
                              "Hold Ctrl before drawing a mask in ZBrush. Mask strokes use mouse compatibility input."))
                }

                Section {
                    NavigationLink {
                        Form {
                            VirtualKeyboardSettingsView(layout: $values.virtualKeyboardLayout, chinese: chinese) { id in
                                onAction(.editKeyboardButton(id, { revised in values.virtualKeyboardLayout = revised }))
                            }
                            if values.virtualKeyboardLayout.isEnabled && !values.virtualKeyboardLayout.buttons.isEmpty {
                                Section {
                                    rowButton("调整按键浮窗", "Arrange Floating Keys",
                                              icon: "arrow.up.and.down.and.arrow.left.and.right", action: .editKeyboardPosition)
                                } footer: {
                                    Text(text("拖动浮窗移动，双指捏合调整大小。", "Drag to move a key. Pinch to resize it."))
                                }
                            }
                        }
                        .navigationTitle(text("虚拟键盘映射", "Virtual Keyboard Mapping"))
                        .navigationBarTitleDisplayMode(.inline)
                    } label: {
                        Label(text("虚拟键盘映射", "Virtual Keyboard Mapping"), systemImage: "keyboard")
                    }
                } footer: {
                    if keyboardNeedsHostUpdate {
                        Text(text("请更新并连接支持虚拟键盘的 Windows 主机。", "Update your Windows host to use the virtual keyboard."))
                    }
                }

                Section(text("通用", "General")) {
                    rowButton("请求刷新关键帧", "Request Keyframe", icon: "arrow.clockwise", action: .requestKeyframe)
                    rowButton("Switch to English", "切换为中文", icon: "globe", action: .switchLanguage)
                }
            }
            .formStyle(.grouped)
            .navigationTitle(text("设置", "Settings"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(text("完成", "Done")) { onAction(.close) }
                }
            }
        }
        .onChange(of: values) { _, latest in onChange(latest) }
    }

    private var zBrushPressure: Binding<Double> {
        Binding(get: { Double(values.zBrushPressurePercent) },
                set: { values.zBrushPressurePercent = Int($0.rounded()) })
    }

    private func gestureEnabled(_ gesture: CustomGestureID) -> Binding<Bool> {
        Binding(get: { values.customGestureBindings[gesture].isEnabled },
                set: { values.customGestureBindings[gesture].isEnabled = $0 })
    }

    private func gestureAction(_ gesture: CustomGestureID) -> Binding<CustomGestureAction> {
        Binding(get: { values.customGestureBindings[gesture].action },
                set: { values.customGestureBindings[gesture].action = $0 })
    }

    private var zBrushPressureRange: ClosedRange<Double> {
        let percent = TxdrPenModifierFlags.zBrushPressureRange
        return Double(percent.lowerBound)...Double(percent.upperBound)
    }

    private func text(_ zh: String, _ en: String) -> String { chinese ? zh : en }

    private func option(_ zh: String, _ en: String, isOn: Binding<Bool>) -> some View {
        Toggle(isOn: isOn) {
            Text(text(zh, en)).fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 4)
    }

    private func rowButton(_ zh: String, _ en: String, icon: String, action: Action) -> some View {
        Button { onAction(action) } label: {
            Label(text(zh, en), systemImage: icon)
                .fixedSize(horizontal: false, vertical: true)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.vertical, 5)
        }
    }
}

private struct PerformanceHUDSettingsView: View {
    @Binding var selection: PerformanceHUDSettings
    let chinese: Bool

    var body: some View {
        Form {
            Section {
                Button(text("全选", "Select All")) { selection.setAll(true) }
                    .disabled(selection.selectedCount == PerformanceHUDMetric.allCases.count)
                Button(text("清空", "Clear All")) { selection.setAll(false) }
                    .disabled(selection.selectedCount == 0)
                Button(text("恢复默认项目", "Restore Defaults")) { selection = PerformanceHUDSettings() }
                    .disabled(selection == PerformanceHUDSettings())
            } header: {
                Text(chinese ? "已选 \(selection.selectedCount) 项" : "\(selection.selectedCount) selected")
            } footer: {
                Text(text("实时保存。串流指标在连接后显示，有线诊断需要有线连接。",
                          "Changes save immediately. Stream metrics appear when connected. Wired diagnostics require a wired connection."))
            }

            ForEach(PerformanceHUDGroup.allCases, id: \.self) { group in
                Section(group.title(chinese: chinese)) {
                    ForEach(PerformanceHUDMetric.allCases.filter { $0.group == group }) { metric in
                        Toggle(metric.title(chinese: chinese), isOn: Binding(
                            get: { selection[metric] },
                            set: { selection[metric] = $0 }
                        ))
                    }
                }
            }
        }
        .navigationTitle(text("自定义性能浮窗信息", "Customize Performance HUD"))
        .navigationBarTitleDisplayMode(.inline)
    }

    private func text(_ zh: String, _ en: String) -> String { chinese ? zh : en }
}
