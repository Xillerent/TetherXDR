import SwiftUI
import UIKit

struct XDRSettingsValues: Equatable {
    var appearance: XDRAppAppearance
    var pencilCursor: PencilCursorSettings
    var followsSystemGlass: Bool
    var glassTransparency: Float
    var hudVisible: Bool
    var hudMetrics: PerformanceHUDSettings
    var oledProtectEnabled: Bool
    var lowLatencyPCMAudio: Bool
    var lightweightStreamOverlays: Bool
    var inputCaptureEnabled: Bool
    var peripheralControl = false
    var peripheralPointer = PointerPreferences()
    var palmRejectionEnabled: Bool
    var zbrushMaskEnabled: Bool
    var zBrushPressurePercent: Int
    var customGestureBindings: CustomGestureBindings
    var virtualKeyboardLayout: VirtualKeyboardLayout
    var gameControlsEnabled: Bool
    var gameTouchClickEnabled: Bool
    var gameProfiles: GameMappingProfiles
    var mouseMode: MouseModeSettings
    var wiredPortSettings: WiredPortSettings
    var wiredBitrateMbps = 0
}

/// Changes are committed on slider release or explicit text entry submission.
struct WiredBitrateSettingsView: View {
    @Binding var mbps: Int
    let chinese: Bool
    @State private var draft = 100
    @State private var entry = "100"
    @State private var pending: Int?
    @State private var confirming = false

    private func text(_ zh: String, _ en: String) -> String { chinese ? zh : en }

    var body: some View {
        Picker(text("视频码率", "Video Bitrate"), selection: Binding(
            get: { mbps != 0 },
            set: { custom in
                if custom { propose(draft) }
                else { mbps = 0 }
            })) {
            Text(text("跟随主机", "Follow Host")).tag(false)
            Text(text("自定义最高视频码率", "Custom Maximum Video Bitrate")).tag(true)
        }
        .pickerStyle(.segmented)
        .onAppear {
            if TxdrWiredBitrate.range.contains(mbps) {
                draft = mbps
                entry = String(mbps)
            }
        }
        .alert(text("确认提高视频码率？", "Increase video bitrate?"), isPresented: $confirming) {
            Button(text("取消", "Cancel"), role: .cancel) { restoreDraft() }
            Button(text("确认提高", "Confirm Increase")) {
                if let pending { mbps = pending; draft = pending; entry = String(pending) }
                pending = nil
            }
        } message: {
            Text(text("请求 \(pending ?? 0) Mbps。高码率可能导致卡顿或延迟增加。",
                      "Request \(pending ?? 0) Mbps. High bitrates may cause stuttering or increased latency."))
        }
        if mbps != 0 {
            LabeledContent(text("视频码率上限", "Video Bitrate Limit"), value: "\(draft) Mbps")
            Slider(value: Binding(get: { Double(draft) }, set: {
                draft = Int($0.rounded())
                entry = String(draft)
            }), in: 1...5000, step: 1, onEditingChanged: { editing in
                if !editing { propose(draft) }
            }) {
                Text(text("视频码率上限", "Video Bitrate Limit"))
            }
            HStack {
                TextField(text("Mbps", "Mbps"), text: $entry)
                    .keyboardType(.numberPad)
                    .onSubmit { submitEntry() }
                Button(text("应用", "Apply")) { submitEntry() }
                    .disabled(parsedEntry == nil)
            }
            Stepper(text("微调", "Fine Adjustment")) {
                if draft < 5000 { propose(draft + 1) }
            } onDecrement: {
                if draft > 1 { propose(draft - 1) }
            }
            Text(text("范围 1–5000 Mbps。实际码率可能低于上限。",
                      "Range 1–5000 Mbps. Actual bitrate may be below the limit."))
                .font(.footnote).foregroundStyle(.secondary)
        }
    }

    private var parsedEntry: Int? {
        guard let value = Int(entry), TxdrWiredBitrate.range.contains(value) else { return nil }
        return value
    }

    private func submitEntry() {
        if let value = parsedEntry { propose(value) }
    }

    private func propose(_ value: Int) {
        guard TxdrWiredBitrate.range.contains(value) else { return }
        if TxdrWiredBitrate.requiresConfirmation(from: mbps, to: value) {
            pending = value
            confirming = true
        } else {
            mbps = value
            draft = value
            entry = String(value)
        }
    }

    private func restoreDraft() {
        pending = nil
        if mbps != 0 { draft = mbps }
        entry = String(draft)
    }
}

struct XDRSettingsView: View {
    enum Action {
        case editHudPosition, editKeyboardPosition, editGamePosition, editMouseButtonPositions
        case requestKeyframe, resetPencil, resetMouse, switchLanguage, close
        case editKeyboardButton(UUID?, (VirtualKeyboardLayout) -> Void)
    }

    let chinese: Bool
    let keyboardNeedsHostUpdate: Bool
    let mouseNeedsHostUpdate: Bool
    let mouseModeNeedsHostUpdate: Bool
    let canArrangeMouseButtons: Bool
    let canResetPencil: Bool
    let canResetMouse: Bool
    @State var values: XDRSettingsValues
    @State private var globalPencilPressurePercent = GlobalPencilPressureSettings.load()
    @State private var wiredPortDraft = ""
    @State private var wiredPortAutoFallbackNotice = false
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
                    rowButton("重置笔光标与触控", "Reset Pencil Cursor and Touch",
                              icon: "arrow.counterclockwise", action: .resetPencil)
                        .disabled(!canResetPencil)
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
                    Text(text("悬浮消失或光标跳点时可重置，视频保持连接。",
                              "Reset if hover disappears or the cursor jumps. Video stays connected."))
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

                inputSection

                mappingSettings
                mouseModeSection

                Section {
                    NavigationLink {
                        USBFilesSettingsView(chinese: chinese)
                    } label: {
                        Label(text("有线文件", "Wired Files"), systemImage: "folder")
                    }
                }

                Section {
                    option("低延迟音频（48 kHz PCM）", "Low-Latency Audio (48 kHz PCM)",
                           isOn: $values.lowLatencyPCMAudio)
                } header: {
                    Text(text("音频", "Audio"))
                } footer: {
                    Text(text("将 Windows 声音传至 iPad。两端都开启才会播放，支持有线和加密 TCP，不适用于 WebRTC。",
                              "Play Windows audio on iPad when enabled on both devices. Available over wired and encrypted TCP connections, not WebRTC."))
                }

                Section(text("通用", "General")) {
                    rowButton("请求刷新关键帧", "Request Keyframe", icon: "arrow.clockwise", action: .requestKeyframe)
                    rowButton("Switch to English", "切换为中文", icon: "globe", action: .switchLanguage)
                }

                Section(text("有线连接", "Wired Connection")) {
                    WiredBitrateSettingsView(mbps: $values.wiredBitrateMbps, chinese: chinese)
                    Toggle(isOn: $values.wiredPortSettings.automatic) {
                        Text(text("自动匹配端口", "Match Port Automatically"))
                    }
                    HStack {
                        Text(text("首选端口", "Preferred Port"))
                        Spacer()
                        TextField("27420", text: $wiredPortDraft)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                            .monospacedDigit()
                            .frame(width: 100)
                            .onChange(of: wiredPortDraft) { _, draft in
                                guard let port = Int(draft), (1...65535).contains(port),
                                      !values.wiredPortSettings.automatic || port != Int(TxdrProtocol.wiredPortRendezvousPort) else { return }
                                wiredPortAutoFallbackNotice = false
                                values.wiredPortSettings.preferredPort = UInt16(port)
                            }
                    }
                    if let port = Int(wiredPortDraft), (1...65535).contains(port),
                       !values.wiredPortSettings.automatic || port != Int(TxdrProtocol.wiredPortRendezvousPort) {
                        EmptyView()
                    } else {
                        Text(text("端口必须介于 1 和 65535；自动模式保留 27423 用于匹配。",
                                  "Port must be 1–65535; automatic mode reserves 27423 for matching."))
                            .font(.footnote)
                            .foregroundStyle(.red)
                    }
                    if wiredPortAutoFallbackNotice {
                        Text(text("27423 是自动匹配服务端口，因此首选端口已改回 27420。关闭自动匹配后可手动使用 27423。",
                                  "27423 is reserved for automatic matching, so the preferred port was reset to 27420. Turn matching off to use 27423 manually."))
                            .font(.footnote)
                            .foregroundStyle(.orange)
                    }
                    Text(text("自动模式优先尝试此端口，再尝试兼容端口。关闭自动匹配后只监听此端口。",
                              "Automatic mode tries this port first, then compatibility ports. Turn matching off to listen on this port only."))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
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
        .onAppear { wiredPortDraft = String(values.wiredPortSettings.preferredPort) }
        .onChange(of: values.wiredPortSettings.automatic) { _, automatic in
            if !automatic, let port = Int(wiredPortDraft), (1...65535).contains(port) {
                values.wiredPortSettings.preferredPort = UInt16(port)
            }
            if automatic && values.wiredPortSettings.preferredPort == TxdrProtocol.wiredPortRendezvousPort {
                wiredPortAutoFallbackNotice = true
                values.wiredPortSettings.preferredPort = TxdrProtocol.defaultTcpPort
                wiredPortDraft = String(TxdrProtocol.defaultTcpPort)
            }
        }
        .onChange(of: values) { _, latest in onChange(latest) }
    }

    private var zBrushPressure: Binding<Double> {
        Binding(get: { Double(values.zBrushPressurePercent) },
                set: { values.zBrushPressurePercent = Int($0.rounded()) })
    }

    var mappingSettings: some View {
        Section {
            Toggle(isOn: virtualKeyboardEnabled) {
                Text(text("虚拟键盘映射", "Virtual Keyboard Mapping"))
            }
            .disabled(values.gameControlsEnabled)
            NavigationLink {
                VirtualKeyboardSettingsView(
                    layout: $values.virtualKeyboardLayout, chinese: chinese,
                    editButton: { id in
                        onAction(.editKeyboardButton(id, { revised in values.virtualKeyboardLayout = revised }))
                    }, arrangeButtons: { onAction(.editKeyboardPosition) }
                )
            } label: {
                Label(text("自定义虚拟键盘映射信息", "Customize Virtual Keyboard Mapping"), systemImage: "keyboard")
            }
            Toggle(isOn: gameControlsEnabled) {
                Text(text("游戏按键映射", "Game Control Mapping"))
            }
            .disabled(values.virtualKeyboardLayout.isEnabled)
            NavigationLink {
                GameMappingSettingsView(profiles: $values.gameProfiles, isEnabled: $values.gameControlsEnabled,
                                        touchClickEnabled: $values.gameTouchClickEnabled,
                                        chinese: chinese, mouseNeedsHostUpdate: mouseNeedsHostUpdate,
                                        arrange: { onAction(.editGamePosition) })
            } label: {
                Label(text("自定义游戏按键映射", "Customize Game Control Mapping"), systemImage: "gamecontroller")
            }
        } footer: {
            if values.gameControlsEnabled || values.virtualKeyboardLayout.isEnabled {
                Text(text("两种映射互斥。关闭当前开启的一项即可切换。",
                          "Only one mapping mode can be enabled. Turn off the active mode to switch."))
            }
            if keyboardNeedsHostUpdate {
                Text(text("请更新并连接支持虚拟键盘的 Windows 主机。", "Update your Windows host to use the virtual keyboard."))
            }
        }
    }

    private var virtualKeyboardEnabled: Binding<Bool> {
        Binding(get: { values.virtualKeyboardLayout.isEnabled }, set: { enabled in
            guard !enabled || !values.gameControlsEnabled else { return }
            values.virtualKeyboardLayout.isEnabled = enabled
        })
    }

    var inputSection: some View {
        Section {
            option("Windows 输入转发", "Forward Windows Input", isOn: $values.inputCaptureEnabled)
            option("移动端外设控制", "Mobile Peripheral Control", isOn: $values.peripheralControl)
                .accessibilityIdentifier("input.mobilePeripherals")
                .disabled(!values.inputCaptureEnabled)
            if values.peripheralControl {
                Text(text("鼠标指针", "Mouse Pointer"))
                    .font(.subheadline).foregroundStyle(.secondary)
                    .listRowSeparator(.hidden, edges: .bottom)
                Picker(text("鼠标指针", "Mouse Pointer"), selection: $values.peripheralPointer.useIPadPointer) {
                    Text("Windows").tag(false)
                    Text("iPadOS").tag(true)
                }
                .pickerStyle(.segmented)
                .accessibilityIdentifier("input.pointerSource")
                .disabled(!values.inputCaptureEnabled)
                if values.peripheralPointer.useIPadPointer {
                    Text(text("使用 iPad 原生指针，速度跟随 iPad 系统设置。",
                              "The iPad pointer follows the system tracking speed."))
                        .font(.footnote).foregroundStyle(.secondary)
                } else {
                    VStack(alignment: .leading, spacing: 6) {
                        HStack {
                            Text(text("外接鼠标灵敏度", "External Mouse Sensitivity"))
                            Spacer()
                            Text("\(Int(values.peripheralPointer.sensitivity))%").monospacedDigit()
                            Button(text("重置", "Reset")) {
                                values.peripheralPointer.sensitivity = PointerPreferences().sensitivity
                            }.buttonStyle(.borderless)
                        }
                        Slider(value: $values.peripheralPointer.sensitivity, in: PointerPreferences.range, step: 1)
                            .accessibilityLabel(text("外接鼠标灵敏度", "External Mouse Sensitivity"))
                            .accessibilityValue("\(Int(values.peripheralPointer.sensitivity))%")
                            .accessibilityIdentifier("input.peripheralSensitivity")
                    }
                    .disabled(!values.inputCaptureEnabled)
                }
                option("反转外接鼠标滚轮", "Reverse External Mouse Wheel", isOn: $values.peripheralPointer.reverseWheel)
                    .accessibilityIdentifier("input.reverseMouseWheel")
                    .disabled(!values.inputCaptureEnabled)
                Text(text("关闭时保持系统滚动方向。", "When off, scrolling follows the system direction."))
                    .font(.footnote).foregroundStyle(.secondary)
            }
            option("ZBrush Ctrl + 笔遮罩", "ZBrush Ctrl + Pencil Mask", isOn: $values.zbrushMaskEnabled)
            option("掌拒防误触", "Palm Rejection", isOn: $values.palmRejectionEnabled)
        } header: {
            Text(text("输入", "Input"))
        } footer: {
            Text(text("开启后，用 iPad 外接键鼠操作 Windows 主屏或副屏。用手指打开 XDR 菜单可暂停转发。",
                      "Use a keyboard and mouse connected to iPad to control the main or extended Windows display. Tap the XDR menu to pause forwarding."))
            Text(text("在 ZBrush 按住 Ctrl 再落笔可画遮罩。这段拖动使用鼠标兼容输入。",
                      "Hold Ctrl before drawing a mask in ZBrush. Mask strokes use mouse compatibility input."))
        }
    }

    var mouseModeSection: some View {
        Section {
            option("鼠标模式", "Mouse Mode", isOn: $values.mouseMode.isEnabled)
                .accessibilityIdentifier("mouseMode.enabled")
            Button { onAction(.resetMouse) } label: {
                Label(text("重置鼠标", "Reset Mouse"), systemImage: "cursorarrow.motionlines")
            }
            .disabled(!values.mouseMode.isEnabled || !canResetMouse)
            .accessibilityIdentifier("mouseMode.reset")
            NavigationLink {
                mouseModeCustomization
            } label: {
                Label(text("自定义鼠标模式", "Customize Mouse Mode"), systemImage: "computermouse")
            }
            .accessibilityIdentifier("mouseMode.customize")
        } footer: {
            if mouseModeNeedsHostUpdate {
                Text(text("请更新 Windows 主机以使用鼠标模式。", "Update the Windows host to use Mouse Mode."))
            }
        }
    }

    var mouseModeCustomization: some View {
        Form {
            Section(text("指针", "Pointer")) {
                mouseModeSlider(text("鼠标灵敏度", "Mouse Sensitivity"), value: $values.mouseMode.sensitivity,
                                range: MouseModeSettings.sensitivityRange, step: 1, percentDivisor: 100)
            }
            Section(text("浮动按键", "Floating Buttons")) {
                ForEach(MouseModeSettings.Button.allCases, id: \.rawValue) { button in
                    mouseModeSlider(button.title(chinese: chinese), value: Binding(
                        get: { values.mouseMode[button] },
                        set: { values.mouseMode[button] = $0 }),
                        range: MouseModeSettings.buttonScaleRange, step: 0.01)
                }
                mouseModeSlider(text("按键不透明度", "Button Opacity"), value: $values.mouseMode.buttonOpacity,
                                range: VirtualKeyboardLayout.buttonOpacityRange, step: 0.01)
                rowButton("调整鼠标按键位置", "Arrange Mouse Buttons",
                          icon: "arrow.up.and.down.and.arrow.left.and.right", action: .editMouseButtonPositions)
                    .disabled(!values.mouseMode.isEnabled || !values.inputCaptureEnabled || !canArrangeMouseButtons)
            }
        }
        .navigationTitle(text("鼠标模式", "Mouse Mode"))
        .navigationBarTitleDisplayMode(.inline)
    }

    private func mouseModeSlider(_ title: String, value: Binding<Double>, range: ClosedRange<Double>,
                                 step: Double, percentDivisor: Double = 1) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            LabeledContent(title, value: (value.wrappedValue / percentDivisor)
                .formatted(.percent.precision(.fractionLength(0))))
            Slider(value: value, in: range, step: step) { Text(title) }
        }
        .padding(.vertical, 5)
    }

    private var gameControlsEnabled: Binding<Bool> {
        Binding(get: { values.gameControlsEnabled }, set: { enabled in
            guard !enabled || !values.virtualKeyboardLayout.isEnabled else { return }
            if enabled && !values.gameControlsEnabled { values.gameTouchClickEnabled = true }
            values.gameControlsEnabled = enabled
        })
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

struct USBFilesSettingsView: View {
    let chinese: Bool
    @Environment(\.scenePhase) private var scenePhase
    @AppStorage(USBFolderSync.enabledKey) private var automatic = false
    @ObservedObject private var sync = USBFolderSync.shared
    @State private var token = USBFiles.token
    @State private var notice = ""
    @State private var registering = false
    @State private var confirmRemoval = false
    @State private var confirmReset = false
    @State private var confirmRecovery = false
    @State private var allowRecovery = false
    @State private var locationOn = UserDefaults.standard.string(forKey: "USBFileDomain") != nil
    @State private var queryID = UUID()

    private func diagnostic(_ error: Error) -> String {
        let failure = error as NSError
        let detail = " (" + failure.domain + " " + String(failure.code) + ")"
        switch USBFiles.installationIssue ?? (error as? USBFiles.LocationError) {
        case .extensionUnavailable:
            return text("未找到文件扩展。请签装时保留并签名 TetherXDRFiles.appex。应用内同步仍可使用。",
                        "Files extension missing. Include and sign TetherXDRFiles.appex. In-app sync remains available.")
        case .invalidIdentity:
            return text("文件扩展与主应用的标识不匹配。请一起重新签名并安装。", "App and extension IDs do not match. Sign and install them together.")
        case .notRegistered:
            return text("系统没有登记新位置，请重试。", "The system did not register the new location. Retry.")
        case .timeout:
            return text("查询文件位置超时，请重试。", "Files location lookup timed out. Please retry.")
        default:
            return error.localizedDescription + detail + text("。请检查签装时是否保留文件扩展，再尝试重置。", " Check extension signing and retry the reset.")
        }
    }

    private func refreshLocation() {
        guard !registering else { return }
        if let issue = USBFiles.installationIssue {
            locationOn = false
            notice = diagnostic(issue)
            return
        }
        let request = UUID()
        queryID = request
        USBFiles.registered { id, error in
            guard queryID == request, !registering else { return }
            token = USBFiles.token
            if let error { notice = diagnostic(error); return }
            locationOn = id != nil
        }
    }

    private func resetLocation(force: Bool = false) {
        queryID = UUID()
        registering = true
        allowRecovery = false
        notice = text("正在重新注册文件位置…", "Registering the Files location…")
        USBFiles.resetLocation(force: force) { error in
            registering = false
            token = USBFiles.token
            locationOn = UserDefaults.standard.string(forKey: "USBFileDomain") != nil
            if let error {
                notice = diagnostic(error)
                allowRecovery = !force && USBFiles.installationIssue == nil && locationOn
            } else {
                notice = text("已重新注册。请在“文件”→“浏览”→“编辑”中打开新位置。", "Registered again. Enable the location in Files → Browse → Edit.")
            }
            sync.settingsChanged()
        }
    }

    private func changeLocation(_ enabled: Bool) {
        queryID = UUID()
        registering = true
        allowRecovery = false
        notice = enabled ? text("正在启用…", "Enabling…") : text("正在等待文件更改完成…", "Waiting for file changes…")
        USBFiles.setEnabled(enabled) { error in
            registering = false
            token = USBFiles.token
            locationOn = UserDefaults.standard.string(forKey: "USBFileDomain") != nil
            if let error { notice = diagnostic(error) }
            else { notice = locationOn ? text("文件位置已启用", "Location enabled") : text("文件位置已停用", "Location disabled") }
            sync.settingsChanged()
        }
    }

    private func text(_ zh: String, _ en: String) -> String { chinese ? zh : en }

    var body: some View {
        Form {
            Section {
                Text(text("在 Windows 文件传输中输入配对码。应用内同步可独立使用。",
                          "Enter this code in Windows File Transfer. In-app sync works independently of Apple Files."))
                Toggle(text("Apple 文件位置", "Apple Files Location"), isOn: Binding(
                    get: { locationOn },
                    set: { enabled in
                        if enabled { changeLocation(true) } else { confirmRemoval = true }
                    }))
                .disabled(registering)
                .alert(text("停用文件位置？", "Disable Files location?"), isPresented: $confirmRemoval) {
                    Button(text("取消", "Cancel"), role: .cancel) {}
                    Button(text("停用", "Disable"), role: .destructive) { changeLocation(false) }
                } message: {
                    Text(text("将先等待文件更改完成，再移除系统中的位置和离线副本。Windows 原件和 SyncRoots 不受影响。",
                              "After pending changes finish, the location and offline copies will be removed. Windows originals and SyncRoots are kept."))
                }
                Text(text("注册后，请在系统“文件”→“浏览”→“编辑”中显示此位置。若位置消失，可重置后再次检查。", "After registration, show this location in Files → Browse → Edit. If it disappears, reset it and check again.")).font(.footnote)
                Button(text("重置文件位置", "Reset Files Location")) { confirmReset = true }
                    .disabled(registering)
                    .alert(text("重置文件位置？", "Reset Files location?"), isPresented: $confirmReset) {
                        Button(text("取消", "Cancel"), role: .cancel) {}
                        Button(text("重置", "Reset")) { resetLocation() }
                    } message: {
                        Text(text("先等待系统完成文件更改，再移除旧位置及离线副本并注册新位置。保留配对码和 SyncRoots。", "Wait for pending changes, remove the old location and offline copies, then register a new location. Pairing and SyncRoots are preserved."))
                    }
                if allowRecovery {
                    Button(text("移除失效位置并重建…", "Remove broken location and rebuild…"), role: .destructive) { confirmRecovery = true }
                        .disabled(registering)
                        .alert(text("跳过等待并移除位置？", "Remove without waiting?"), isPresented: $confirmRecovery) {
                            Button(text("取消", "Cancel"), role: .cancel) {}
                            Button(text("移除并重建", "Remove and rebuild"), role: .destructive) { resetLocation(force: true) }
                        } message: {
                            Text(text("此操作可能丢失系统“文件”中尚未上传的修改和离线副本。请先另存重要文件。Windows 原件和 SyncRoots 保留。",
                                      "Unsynced changes in Apple Files and offline copies may be lost. Save important files elsewhere first. Windows originals and SyncRoots are kept."))
                        }
                }
                Text(text("“TetherXDR · PC”最外层只列出共享项目。请进入读写目录后新建、粘贴或改名。", "TetherXDR · PC lists shares at the top level. Open a writable folder to create, paste or rename items."))
                    .font(.footnote).foregroundStyle(.secondary)
                if let token {
                    Text(token).font(.system(.body, design: .monospaced)).textSelection(.enabled)
                    Button(text("复制配对码", "Copy Pairing Code")) {
                        UIPasteboard.general.string = token
                        notice = text("配对码已复制", "Pairing code copied")
                    }
                }
                if !notice.isEmpty { Text(notice).font(.footnote) }
            }
            Section {
                Toggle(text("自动同步", "Automatic Sync"), isOn: $automatic)
                    .disabled(token == nil)
                    .onChange(of: automatic) { _, _ in sync.settingsChanged() }
                if !sync.status.isEmpty { Text(sync.status).font(.footnote) }
            } footer: {
                Text(text("前台同步授权的文件或文件夹至本 App 的 Documents/SyncRoots。原 Sync 数据保留。删除不会同步。",
                          "Syncs authorized files and folders to Documents/SyncRoots while in the foreground. Existing Sync data is preserved. Deletions are never propagated."))
            }
        }
        .onAppear {
            if token == nil {
                _ = USBFiles.pairingIdentity()
                token = USBFiles.token
                sync.settingsChanged()
            }
            refreshLocation()
        }
        .onChange(of: scenePhase) { _, phase in
            if phase == .active { refreshLocation() }
        }
        .navigationTitle(text("有线文件", "Wired Files"))
    }
}
