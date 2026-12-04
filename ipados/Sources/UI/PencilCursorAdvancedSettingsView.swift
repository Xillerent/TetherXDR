import SwiftUI
import UIKit

struct PencilCursorAdvancedSettingsView: View {
    @Binding var settings: PencilCursorSettings
    let chinese: Bool

    private var outlineColor: Binding<Color> {
        Binding {
            Color(red: settings.red, green: settings.green, blue: settings.blue)
        } set: { color in
            var red: CGFloat = 0
            var green: CGFloat = 0
            var blue: CGFloat = 0
            UIColor(color).getRed(&red, green: &green, blue: &blue, alpha: nil)
            settings.red = Double(red)
            settings.green = Double(green)
            settings.blue = Double(blue)
        }
    }

    var body: some View {
        Form {
            Section {
                Picker(chinese ? "显示时机" : "Visibility", selection: $settings.visibility) {
                    Text(chinese ? "仅悬停" : "Hover Only").tag(PencilCursorVisibility.hover)
                    Text(chinese ? "仅使用中" : "In Use Only").tag(PencilCursorVisibility.contact)
                    Text(chinese ? "悬停和使用中" : "Hover and In Use").tag(PencilCursorVisibility.both)
                }
                .pickerStyle(.inline)
            } header: {
                Text(chinese ? "高级光标显示" : "Advanced Cursor Display")
            } footer: {
                Text(chinese
                     ? "悬停指 Apple Pencil 接近屏幕但尚未接触；使用中指笔尖接触屏幕。"
                     : "Hover means Apple Pencil is near the screen without touching it. In Use means the tip is touching the screen.")
            }

            Section {
                Picker(chinese ? "轮廓样式" : "Outline Style", selection: $settings.outline) {
                    Text(chinese ? "自动高对比度" : "Automatic High Contrast").tag(PencilCursorOutline.automatic)
                    Text(chinese ? "自定义颜色" : "Custom Color").tag(PencilCursorOutline.custom)
                }
                if settings.outline == .custom {
                    ColorPicker(chinese ? "轮廓颜色" : "Outline Color", selection: outlineColor, supportsOpacity: false)
                        .accessibilityLabel(chinese ? "选择光标轮廓颜色" : "Choose cursor outline color")
                }
            } header: {
                Text(chinese ? "光标轮廓样式" : "Cursor Outline Style")
            } footer: {
                Text(chinese
                     ? "自动模式会根据画面明暗选择清晰可见的轮廓颜色。"
                     : "Automatic mode chooses a clearly visible outline based on the image brightness.")
            }
        }
        .formStyle(.grouped)
        .navigationTitle(chinese ? "高级光标设置" : "Advanced Cursor Settings")
        .navigationBarTitleDisplayMode(.inline)
    }
}
