import SwiftUI

struct XDRSettingsValues: Equatable {
    var followsSystemGlass: Bool
    var glassTransparency: Float
    var hudVisible: Bool
    var oledProtectEnabled: Bool
    var lightweightStreamOverlays: Bool
    var inputCaptureEnabled: Bool
    var palmRejectionEnabled: Bool
    var zbrushMaskEnabled: Bool
}

struct XDRSettingsView: View {
    enum Action { case editHudPosition, requestKeyframe, switchLanguage, close }

    let chinese: Bool
    @State var values: XDRSettingsValues
    let onChange: (XDRSettingsValues) -> Void
    let onAction: (Action) -> Void

    var body: some View {
        NavigationStack {
            Form {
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

                Section(text("显示", "Display")) {
                    option("显示性能浮窗", "Show Performance HUD", isOn: $values.hudVisible)
                    rowButton("自定义性能浮窗位置", "Customize HUD Position", icon: "arrow.up.and.down.and.arrow.left.and.right", action: .editHudPosition)
                    option("OLED 护屏", "OLED Care", isOn: $values.oledProtectEnabled)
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
