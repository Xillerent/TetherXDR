import SwiftUI

/// Standalone section for the app's existing settings form. Bind the value to
/// `globalPencilPressurePercent` and persist changes with GlobalPencilPressureSettings.save.
struct GlobalPencilPressureSettingsView: View {
    @Binding var percent: Int
    let chinese: Bool

    var body: some View {
        Section {
            LabeledContent(chinese ? "Apple Pencil 笔压强度" : "Apple Pencil Pressure") {
                Text("\(percent)%")
                    .monospacedDigit()
            }
            Slider(value: Binding(get: { Double(percent) },
                                  set: { percent = Int($0.rounded()) }),
                   in: Double(TxdrPenModifierFlags.globalPressureRange.lowerBound)...Double(TxdrPenModifierFlags.globalPressureRange.upperBound),
                   step: 5) {
                Text(chinese ? "Apple Pencil 笔压强度" : "Apple Pencil Pressure")
            }
            Button(chinese ? "恢复默认值（100%）" : "Reset to 100%") {
                percent = TxdrPenModifierFlags.defaultGlobalPressurePercent
            }
            .disabled(percent == TxdrPenModifierFlags.defaultGlobalPressurePercent)
            Text(chinese
                 ? "应用于所有 Windows 应用。100% 保持原始笔压；ZBrush 专属调节独立应用。"
                 : "Applies to all Windows apps. 100% preserves raw pressure; ZBrush tuning is applied independently.")
                .font(.footnote)
                .foregroundStyle(.secondary)
        }
        .onChange(of: percent) { _, latest in
            GlobalPencilPressureSettings.save(latest)
        }
    }
}
