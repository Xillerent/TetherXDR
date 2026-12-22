import SwiftUI

final class DisplayTargetPickerState: ObservableObject {
    @Published var currentHost: String?
    @Published var defaultID: String?
    @Published var canSaveDefault = false
    @Published var savedDefaults: [String: String] = [:]
    @Published var targets: [TxdrDisplayTarget]?
    @Published var active: TxdrDisplayTargetStatus?
    @Published var pending = false
    @Published var error: TxdrDisplayTargetStatus.Result?
    @Published var timedOut = false
    @Published var isConnected = true
    @Published var supportsDisplayTargets = true
    @Published var connectionStatus = ""
}

struct DisplayTargetPicker: View {
    @ObservedObject var state: DisplayTargetPickerState
    let chinese: Bool
    let onDefault: (String?) -> Void
    let onRemoveDefault: (String) -> Void
    let onRefresh: () -> Void
    let onSelect: (TxdrDisplaySelection) -> Void
    let onReconnect: () -> Void
    let onClose: () -> Void

    @State private var selection = TxdrDisplaySelection()
    @State private var edited = false

    private var selectedTarget: TxdrDisplayTarget? {
        state.targets?.first { $0.id == selection.id }
    }

    private var selectingExtendedWhileOffline: Bool {
        selection.id.isEmpty && (!state.isConnected || !state.supportsDisplayTargets)
    }

    private var targetID: Binding<String> {
        Binding(get: { selection.id }, set: {
            edited = true
            selection = TxdrDisplaySelection(id: $0)
        })
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Picker(chinese ? "选择屏幕" : "Display", selection: targetID) {
                        Text(chinese ? "XDR 扩展屏" : "XDR Extended Display").tag("")
                        ForEach(state.targets ?? []) { target in
                            Text(target.name).tag(target.id).disabled(!state.isConnected || !state.supportsDisplayTargets)
                        }
                    }
                    if let selectedTarget {
                        LabeledContent(chinese ? "原屏幕" : "Source", value: desktopDetails(selectedTarget))
                    }
                    if let active = state.active {
                        LabeledContent(chinese ? "正在操控" : "Controlling", value: activeName(active))
                    }
                } footer: {
                    if state.isConnected && !state.supportsDisplayTargets {
                        Text(chinese ? "当前主机不支持物理屏幕选择；仍可重新连接到 XDR 扩展屏。" : "This host does not support physical display selection. You can still reconnect to XDR Extended Display.")
                    } else if state.targets == nil && !state.timedOut && state.isConnected {
                        ProgressView(chinese ? "正在读取 Windows 屏幕" : "Reading Windows displays")
                    } else if state.targets?.isEmpty == true {
                        Text(chinese ? "当前没有可捕获的物理屏幕。" : "No physical display is available for capture.")
                    }
                }
                if let target = selectedTarget {
                    Section {
                        Picker(chinese ? "串流分辨率" : "Stream Resolution", selection: resolution(for: target)) {
                            Text(chinese ? "原始（\(target.width) × \(target.height)）" :
                                            "Original (\(target.width) × \(target.height))").tag(UInt16(0))
                            ForEach(resolutions(for: target), id: \.width) { size in
                                Text("\(size.width) × \(size.height)").tag(size.width)
                            }
                        }
                        Picker(chinese ? "显示缩放（DPI）" : "Display Scaling (DPI)", selection: scale(for: target)) {
                            Text(chinese ? "跟随原屏幕（\(target.scale)%）" :
                                            "Match Display (\(target.scale)%)").tag(UInt16(0))
                            ForEach([UInt16(100), 125, 150, 175, 200, 225, 250, 300]
                                .filter { $0 != target.scale }, id: \.self) { value in
                                Text("\(value)%").tag(value)
                            }
                        }
                    } footer: {
                        Text(chinese
                             ? "镜像画面以原比例居中显示。缩放决定 iPad 上的逻辑画幅，Windows 显示设置保持原样。"
                             : "The mirrored image is centered at its original aspect ratio. Scaling sets its logical size on iPad. Windows display settings stay the same.")
                    }
                }
                Section {
                    Button(chinese ? "设为启动默认屏幕" : "Set as startup display") {
                        onDefault(selectedTarget?.name ?? "")
                    }.disabled(!state.canSaveDefault || state.defaultID == (selectedTarget?.name ?? "") ||
                               (!selection.id.isEmpty && !(selectedTarget.map {
                                    DisplayDefaults.canSave($0, targets: state.targets ?? [])
                               } ?? false)))
                    if state.defaultID != nil {
                        Button(chinese ? "删除启动默认屏幕" : "Remove startup display", role: .destructive) {
                            onDefault(nil)
                        }
                    }
                    ForEach(state.savedDefaults.keys.sorted(), id: \.self) { host in
                        if host != state.currentHost, let name = state.savedDefaults[host] {
                            Button((chinese ? "删除已保存：" : "Remove saved: ") +
                                   (name.isEmpty ? (chinese ? "XDR 扩展屏" : "XDR Extended Display") : name), role: .destructive) {
                                onRemoveDefault(host)
                            }
                        }
                    }
                } footer: {
                    if let id = state.defaultID {
                        Text((chinese ? "启动默认：" : "Startup display: ") +
                             (id.isEmpty ? (chinese ? "XDR 扩展屏" : "XDR Extended Display") :
                                id))
                    }
                }
                if let message = statusMessage {
                    Section {
                        Text(message).foregroundStyle(.secondary)
                    }
                }
                Section {
                    Button(selectingExtendedWhileOffline
                           ? (chinese ? "恢复扩展屏并重连" : "Recover Extended Display and Reconnect")
                           : (chinese ? "确认切换" : "Switch Display")) { onSelect(selection) }
                        .disabled(state.pending || (!selection.id.isEmpty && (!state.isConnected || state.targets == nil)))
                        .accessibilityIdentifier("confirmDisplayTarget")
                    if !selectingExtendedWhileOffline || !selection.id.isEmpty {
                        Button(chinese ? "重新连接到 XDR 扩展屏" : "Reconnect to XDR Extended Display", action: onReconnect)
                            .accessibilityIdentifier("reconnectExtendedDisplay")
                    }
                    Button(chinese ? "刷新屏幕列表" : "Refresh Displays", action: onRefresh)
                        .disabled(state.pending || !state.isConnected || !state.supportsDisplayTargets)
                }
            }
            .navigationTitle(chinese ? "切换操控屏幕" : "Switch Controlled Display")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(chinese ? "关闭" : "Close", action: onClose).disabled(state.pending)
                }
            }
        }
        .interactiveDismissDisabled(state.pending)
        .onAppear { synchronizeSelection() }
        .onChange(of: state.active) { _, _ in synchronizeSelection() }
        .onChange(of: state.targets) { _, _ in synchronizeSelection() }
        .onChange(of: state.isConnected) { _, connected in
            if connected { synchronizeSelection() }
            else { selection = TxdrDisplaySelection(); edited = false }
        }
    }

    private var statusMessage: String? {
        if !state.isConnected {
            let detail = state.connectionStatus.isEmpty
                ? (chinese ? "Windows 连接已断开。" : "The Windows connection ended.")
                : state.connectionStatus
            return detail + (chinese ? " 可选择 XDR 扩展屏并重新连接。" : " Select XDR Extended Display or use Reconnect to resume.")
        }
        if state.pending { return chinese ? "正在切换屏幕…" : "Switching displays…" }
        if state.timedOut { return chinese ? "Windows 未及时响应。请刷新列表，确认当前屏幕。" :
                                            "Windows did not respond in time. Refresh to check the active display." }
        switch state.error {
        case .invalid: return chinese ? "屏幕或分辨率已不可用，请刷新后重试。" : "The display or resolution is unavailable. Refresh and try again."
        case .reverted: return chinese ? "无法切换到所选屏幕。请尝试较低的串流分辨率。" : "Could not switch to this display. Try a lower stream resolution."
        case .busy: return chinese ? "Windows 正在切换，请稍后重试。" : "Windows is switching displays. Try again in a moment."
        default: return nil
        }
    }

    private func activeName(_ active: TxdrDisplayTargetStatus) -> String {
        if active.id.isEmpty { return chinese ? "XDR 扩展屏" : "XDR Extended Display" }
        return state.targets?.first(where: { $0.id == active.id })?.name ?? active.id
    }

    private func desktopDetails(_ target: TxdrDisplayTarget) -> String {
        var details = ["\(target.width) × \(target.height)", "\(target.scale)%"]
        if target.refreshRate > 0 { details.append("\(target.refreshRate) Hz") }
        if target.isPrimary { details.append(chinese ? "主屏幕" : "Primary") }
        if target.isHDR { details.append("HDR") }
        return details.joined(separator: " · ")
    }

    private struct Resolution: Identifiable {
        let width: UInt16
        let height: UInt16
        var id: UInt16 { width }
    }

    private func resolutions(for target: TxdrDisplayTarget) -> [Resolution] {
        var options = [Resolution]()
        let native = Resolution(width: target.width, height: target.height)
        for percent in [75, 50, 25] {
            let width = UInt16(Int(target.width) * percent / 200 * 2)
            let height = UInt16(Int(target.height) * percent / 200 * 2)
            if width >= 320, height >= 240, width < native.width,
               !options.contains(where: { $0.width == width }) {
                options.append(Resolution(width: width, height: height))
            }
        }
        if let active = state.active, active.id == target.id, active.outputWidth > 0,
           active.outputWidth != target.width || active.outputHeight != target.height,
           !options.contains(where: { $0.width == active.outputWidth }) {
            options.insert(Resolution(width: active.outputWidth, height: active.outputHeight), at: 0)
        }
        return options
    }

    private func resolution(for target: TxdrDisplayTarget) -> Binding<UInt16> {
        Binding(get: { selection.width }, set: { width in
            edited = true
            selection.width = width
            selection.height = resolutions(for: target).first(where: { $0.width == width })?.height ?? 0
        })
    }

    private func scale(for target: TxdrDisplayTarget) -> Binding<UInt16> {
        Binding(get: { selection.scale }, set: {
            edited = true
            selection.scale = $0
        })
    }

    private func synchronizeSelection() {
        guard let targets = state.targets else { return }
        if edited {
            if !selection.id.isEmpty && !targets.contains(where: { $0.id == selection.id }) {
                selection = TxdrDisplaySelection()
            }
            return
        }
        guard let active = state.active, let target = targets.first(where: { $0.id == active.id }) else {
            selection = TxdrDisplaySelection()
            return
        }
        selection = active.selection
        if active.outputWidth == target.width && active.outputHeight == target.height {
            selection.width = 0
            selection.height = 0
        }
        if active.scale == target.scale { selection.scale = 0 }
    }
}
