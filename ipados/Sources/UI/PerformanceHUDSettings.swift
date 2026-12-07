import Foundation

enum PerformanceHUDGroup: CaseIterable, Hashable {
    case display, connection, latency, device

    func title(chinese: Bool) -> String {
        switch self {
        case .display: return chinese ? "显示与解码" : "Display & Decoding"
        case .connection: return chinese ? "连接与码率" : "Connection & Bitrate"
        case .latency: return chinese ? "各阶段耗时" : "Stage Timings"
        case .device: return chinese ? "iPad 状态" : "iPad Status"
        }
    }
}

enum PerformanceHUDMetric: String, CaseIterable, Identifiable {
    case syncRate, presentedFPS, hostFPS, streamSize, streamColor, streamChroma, decoder, outputVerdict
    case configuredRefresh, pipelineFPS, presentedSize
    case connection, measuredBitrate, targetBitrate, linkAdaptation, sessionTraffic, connectionLatency, packetLoss, negotiatedRate, cable
    case capture, convert, encode, transfer, decode, queue, render, total
    case thermalState, lowPowerMode

    var id: String { rawValue }

    var group: PerformanceHUDGroup {
        switch self {
        case .syncRate, .presentedFPS, .hostFPS, .streamSize, .streamColor, .streamChroma, .decoder,
             .outputVerdict, .configuredRefresh, .pipelineFPS, .presentedSize:
            return .display
        case .connection, .measuredBitrate, .targetBitrate, .linkAdaptation, .sessionTraffic, .connectionLatency, .packetLoss,
             .negotiatedRate, .cable:
            return .connection
        case .capture, .convert, .encode, .transfer, .decode, .queue, .render, .total:
            return .latency
        case .thermalState, .lowPowerMode:
            return .device
        }
    }

    var enabledByDefault: Bool {
        switch self {
        case .configuredRefresh, .pipelineFPS, .presentedSize, .sessionTraffic, .connectionLatency, .packetLoss,
             .thermalState, .lowPowerMode: return false
        default: return true
        }
    }

    func title(chinese: Bool) -> String {
        switch self {
        case .syncRate: return chinese ? "iPad 显示同步率" : "iPad Display Sync Rate"
        case .presentedFPS: return chinese ? "iPad 呈现帧率" : "iPad Presented FPS"
        case .hostFPS: return chinese ? "Windows 输出帧率" : "Windows Output FPS"
        case .streamSize: return chinese ? "串流分辨率" : "Stream Resolution"
        case .streamColor: return chinese ? "串流色域与位深" : "Stream Color & Bit Depth"
        case .streamChroma: return chinese ? "色度采样" : "Chroma Sampling"
        case .decoder: return chinese ? "解码方式与像素格式" : "Decoder & Pixel Format"
        case .outputVerdict: return chinese ? "输出状态与限制" : "Output Status & Limits"
        case .configuredRefresh: return chinese ? "配置刷新率" : "Configured Refresh Rate"
        case .pipelineFPS: return chinese ? "解码与提交帧率" : "Decoded & Submitted FPS"
        case .presentedSize: return chinese ? "已呈现视频尺寸" : "Presented Video Size"
        case .connection: return chinese ? "连接方式与状态" : "Connection Type & Status"
        case .measuredBitrate: return chinese ? "实测码率" : "Measured Bitrate"
        case .targetBitrate: return chinese ? "目标码率" : "Target Bitrate"
        case .linkAdaptation: return chinese ? "自适应降档与发送帧率" : "Adaptation & Send FPS"
        case .sessionTraffic: return chinese ? "本次连接已用流量" : "Session Data Usage"
        case .connectionLatency: return chinese ? "连接往返延迟" : "Connection Round-Trip Time"
        case .packetLoss: return chinese ? "丢包与重传" : "Packet Loss & Retransmission"
        case .negotiatedRate: return chinese ? "有线协商速率" : "Negotiated Wired Rate"
        case .cable: return chinese ? "线材能力" : "Cable Capability"
        case .capture: return chinese ? "画面采集" : "Capture"
        case .convert: return chinese ? "像素转换" : "Conversion"
        case .encode: return chinese ? "视频编码" : "Encoding"
        case .transfer: return chinese ? "数据传输" : "Transfer"
        case .decode: return chinese ? "视频解码" : "Decoding"
        case .queue: return chinese ? "渲染前排队" : "Render Queue"
        case .render: return chinese ? "画面渲染" : "Rendering"
        case .total: return chinese ? "各阶段耗时合计" : "Combined Stage Time"
        case .thermalState: return chinese ? "温度状态" : "Thermal State"
        case .lowPowerMode: return chinese ? "低电量模式" : "Low Power Mode"
        }
    }
}

struct PerformanceHUDSettings: Equatable {
    private static let defaultsKey = "TetherXDR.performanceHUDMetrics"
    // Store overrides so new metrics can honor their defaults after upgrades.
    private var overrides: [PerformanceHUDMetric: Bool] = [:]

    subscript(metric: PerformanceHUDMetric) -> Bool {
        get { overrides[metric] ?? metric.enabledByDefault }
        set { overrides[metric] = newValue == metric.enabledByDefault ? nil : newValue }
    }

    var selectedCount: Int { PerformanceHUDMetric.allCases.filter { self[$0] }.count }

    mutating func setAll(_ enabled: Bool) {
        for metric in PerformanceHUDMetric.allCases { self[metric] = enabled }
    }

    func line(_ values: [(PerformanceHUDMetric, String?)]) -> String? {
        let selected = values.compactMap { metric, value in self[metric] ? value : nil }
        return selected.isEmpty ? nil : selected.joined(separator: " · ")
    }

    static func load(from defaults: UserDefaults = .standard) -> Self {
        var settings = Self()
        for (key, value) in defaults.dictionary(forKey: defaultsKey) ?? [:] {
            guard let metric = PerformanceHUDMetric(rawValue: key), let enabled = value as? Bool else { continue }
            settings[metric] = enabled
        }
        return settings
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(Dictionary(uniqueKeysWithValues: overrides.map { ($0.key.rawValue, $0.value) }),
                     forKey: Self.defaultsKey)
    }
}
