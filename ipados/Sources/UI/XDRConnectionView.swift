import SwiftUI

struct XDRConnectionView: View {
    let chinese: Bool
    let fpsLimit: Int
    @State var preferences: ConnectionPreferences
    @State private var saveFailed = false
    @State private var pairingFailed = false
    @State private var readingPairing = false
    let apply: (ConnectionPreferences) -> Bool
    let cancel: () -> Void
    let requestPairing: ((@escaping (WirelessPairingDetails?) -> Void) -> Void)?

    init(chinese: Bool, fpsLimit: Int, preferences: ConnectionPreferences,
         requestPairing: ((@escaping (WirelessPairingDetails?) -> Void) -> Void)?,
         apply: @escaping (ConnectionPreferences) -> Bool, cancel: @escaping () -> Void) {
        self.chinese = chinese
        self.fpsLimit = fpsLimit
        _preferences = State(initialValue: preferences)
        self.apply = apply
        self.cancel = cancel
        self.requestPairing = requestPairing
    }

    private func text(_ zh: String, _ en: String) -> String { chinese ? zh : en }

    var body: some View {
        NavigationStack {
            Form {
                Picker(text("连接模式", "Connection mode"), selection: Binding(
                    get: { preferences.webRTC ? 2 : (preferences.wireless ? 1 : 0) },
                    set: { value in
                        preferences.webRTC = value == 2
                        preferences.wireless = value == 1
                    })) {
                    Text(text("有线", "Wired")).tag(0)
                    Text(text("无线", "Wireless TCP")).tag(1)
                    Text("WebRTC").tag(2)
                }
                .pickerStyle(.segmented)

                if preferences.webRTC {
                    Section(text("WebRTC 画质", "WebRTC quality")) {
                        Picker(text("分辨率", "Resolution"), selection: Binding(
                            get: { preferences.webRTCQualityWidth },
                            set: { width in
                                preferences.webRTCQualityWidth = width
                                switch width {
                                case 960: preferences.webRTCQualityHeight = 540
                                case 1280: preferences.webRTCQualityHeight = 720
                                case 1920: preferences.webRTCQualityHeight = 1080
                                case -1: preferences.webRTCQualityHeight = -1
                                default: preferences.webRTCQualityHeight = 0
                                }
                            })) {
                            Text(text("自动", "Auto")).tag(0)
                            Text(text("原画", "Native")).tag(-1)
                            Text("540p").tag(960)
                            Text("720p").tag(1280)
                            Text("1080p").tag(1920)
                        }
                        Picker(text("帧率", "Frame rate"), selection: $preferences.webRTCQualityFps) {
                            Text(text("自动", "Auto")).tag(0)
                            ForEach([30, 60, 90, 120].filter { $0 <= fpsLimit }, id: \.self) { fps in
                                Text("\(fps) FPS").tag(fps)
                            }
                        }
                        .pickerStyle(.segmented)
                        Picker(text("颜色画质", "Color quality"), selection: $preferences.webRTCColorQuality) {
                            Text(text("平衡", "Balanced")).tag(0)
                            Text(text("细节优先", "Detail first")).tag(1)
                            Text(text("最高", "Max detail")).tag(2)
                        }
                        .pickerStyle(.segmented)
                        Text(preferences.webRTCColorQuality == 2
                             ? text("最高细节采用更平滑的色度缩减和更强的编码细节分配；需要更多带宽。视频仍为 Rec.709 8-bit 4:2:0，不是 P3 或 HDR。",
                                    "Max detail uses smoother chroma downsampling and stronger encoder detail allocation; it needs more bandwidth. Video remains Rec.709 8-bit 4:2:0, not P3 or HDR.")
                             : preferences.webRTCColorQuality == 1
                                ? text("细节优先会根据连接可用带宽提高色彩细节；实际效果取决于网络与画面，不代表 10-bit/HDR。",
                                       "Detail first increases color detail as connection bandwidth allows; results depend on the network and content. This does not imply 10-bit or HDR.")
                                : text("平衡模式兼顾色彩细节与带宽使用。",
                                       "Balanced mode balances color detail and bandwidth use."))
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                    Section(text("WebRTC 码率", "WebRTC bitrate")) {
                        Picker(text("码率", "Bitrate"), selection: $preferences.webRTCCustomBitrate) {
                            Text(text("自动", "Auto")).tag(false)
                            Text(text("自定义", "Custom")).tag(true)
                        }
                        .pickerStyle(.segmented)
                        if preferences.webRTCCustomBitrate {
                            let range = ConnectionPreferences.webRTCBitrateRange
                            LabeledContent(text("视频码率上限", "Video bitrate limit"),
                                           value: "\(preferences.webRTCBitrateMbps) Mbps")
                            Slider(value: Binding(get: { Double(preferences.webRTCBitrateMbps) },
                                                  set: { preferences.webRTCBitrateMbps = Int($0) }),
                                   in: Double(range.lowerBound)...Double(range.upperBound), step: 1) {
                                Text(text("视频码率上限", "Video bitrate limit"))
                            }
                            Text(text("主机会根据网络状况调节码率，起步档和后续码率都受此上限约束。",
                                      "The host adapts to the connection. This limit applies at startup and throughout streaming."))
                                .font(.footnote).foregroundStyle(.secondary)
                        }
                    }
                    Section(text("WebRTC 连接", "WebRTC connection")) {
                        TextField("HTTPS signaling base URL", text: $preferences.signalingURL)
                            .textInputAutocapitalization(.never).autocorrectionDisabled().keyboardType(.URL)
                        TextField("STUN URL", text: $preferences.stunURL)
                            .textInputAutocapitalization(.never).autocorrectionDisabled()
                        TextField("TURN URL (optional)", text: $preferences.turnURL)
                            .textInputAutocapitalization(.never).autocorrectionDisabled()
                        TextField("TURN ephemeral username", text: $preferences.turnUsername)
                            .textInputAutocapitalization(.never).autocorrectionDisabled()
                        SecureField("TURN ephemeral password", text: $preferences.turnPassword)
                        Toggle(text("强制 TURN 中继", "Force TURN relay"), isOn: $preferences.forceTurn)
                        readUSBPairing(includeAddress: false)
                        pairingKeyField
                        if !WirelessCrypto.isPairingKey(preferences.key) {
                            Text(text("应用前请输入完整的 64 位 Windows 配对密钥。", "Enter the full 64-character Windows pairing key to apply."))
                                .foregroundStyle(.secondary)
                        }
                        Text(text("Windows 必须提供同一配对密钥。优先尝试直连 ICE；强制 TURN 可固定走中继。公开 signaling 地址必须使用 HTTPS。",
                                  "Use the same pairing key as Windows. ICE tries a direct path first; Force TURN pins the route to a relay. Public signaling URLs require HTTPS."))
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                }

                if preferences.wireless && !preferences.webRTC {
                    Section(text("连接 Windows", "Connect to Windows")) {
                        readUSBPairing(includeAddress: true)
                        Picker(text("网络路径", "Network route"), selection: $preferences.viaRelay) {
                            Text(text("直连", "Direct")).tag(false)
                            Text(text("跨网中继", "Internet relay")).tag(true)
                        }
                        TextField(preferences.viaRelay ? text("中继地址", "Relay address") : text("Windows 直连地址", "Windows direct address"), text: $preferences.address)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .keyboardType(.URL)
                        pairingKeyField
                        Text(preferences.viaRelay
                             ? text("在 Windows 和 iPad 填写同一个可访问的中继地址。", "Enter the same reachable relay address in Windows and on iPad.")
                             : text("同一 Tailscale 网络下，请填 Windows 的 Tailscale IPv4（100.x），不要填局域网 IP。配对密钥仍需从 Windows 获取。", "On the same Tailscale network, enter the Windows Tailscale IPv4 (100.x), not its LAN address. Get the pairing key from Windows."))
                            .font(.footnote).foregroundStyle(.secondary)
                    }

                    Section {
                        Picker(text("清晰度", "Resolution"), selection: $preferences.profile.quality) {
                            Text(text("省流 · 1080p", "Data saver · 1080p")).tag(0)
                            Text(text("高清 · 1080p", "HD · 1080p")).tag(1)
                            Text(text("超清 · 1440p", "Ultra · 1440p")).tag(2)
                            Text(text("原画", "Native resolution")).tag(3)
                        }
                        Picker(text("帧率", "Frame rate"), selection: $preferences.profile.fps) {
                            ForEach([30, 60, 90, 120].filter { $0 <= fpsLimit }, id: \.self) { fps in
                                Text("\(fps) FPS").tag(fps)
                            }
                        }
                        .pickerStyle(.segmented)
                        Picker(text("码率", "Bitrate"), selection: $preferences.profile.custom) {
                            Text(text("预设码率", "Preset bitrate")).tag(false)
                            Text(text("自定义码率", "Custom bitrate")).tag(true)
                        }
                        .pickerStyle(.segmented)
                        if preferences.profile.custom {
                            Slider(value: Binding(get: { Double(preferences.profile.customMbps) },
                                                  set: { preferences.profile.customMbps = Int($0) }),
                                   in: Double(ConnectionPreferences.wirelessBitrateRange.lowerBound)...Double(ConnectionPreferences.wirelessBitrateRange.upperBound), step: 1) { Text(text("目标视频码率", "Target video bitrate")) }
                        }
                        LabeledContent(text("目标视频码率", "Target video bitrate"), value: "\(preferences.profile.bitrate) Mbps")
                    } header: {
                        Text(text("串流画质", "Stream quality"))
                    } footer: {
                        let estimate = Double(preferences.profile.bitrate) * 7.5
                        Text(text("视频约 \(Int(estimate.rounded())) MB/分钟，实际用量随画面和网络变化。",
                                  "About \(Int(estimate.rounded())) MB/min for video. Actual usage varies."))
                    }
                }
            }
            .navigationTitle(text("连接与画质", "Connection and Quality"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button(text("取消", "Cancel"), action: cancel) }
                ToolbarItem(placement: .confirmationAction) {
                    Button(text("应用", "Apply")) { saveFailed = !apply(preferences) }
                        .disabled((preferences.wireless && !preferences.webRTC && preferences.destination == nil) ||
                                  (preferences.webRTC && !WirelessCrypto.isPairingKey(preferences.key)))
                }
            }
            .alert(text("无法保存配对密钥", "Could not save pairing key"), isPresented: $saveFailed) {
                Button(text("确定", "OK"), role: .cancel) { }
            }
            .alert(text("未收到 USB 配对信息", "No USB pairing details received"), isPresented: $pairingFailed) {
                Button(text("确定", "OK"), role: .cancel) { }
            } message: {
                Text(text("请确认 USB 串流已连接，并在 Windows 端启用无线连接。",
                          "Make sure USB streaming is connected and wireless is enabled on Windows."))
            }
            .onAppear {
                if preferences.profile.fps > fpsLimit { preferences.profile.fps = min(fpsLimit, 60) }
                if preferences.webRTCQualityFps > fpsLimit { preferences.webRTCQualityFps = 0 }
            }
        }
    }

    private var pairingKeyField: some View {
        SecureField(text("Windows 配对密钥", "Windows pairing key"), text: $preferences.key)
            .textInputAutocapitalization(.never)
            .autocorrectionDisabled()
            .onChange(of: preferences.key) { _, value in
                let clean = value.trimmingCharacters(in: .whitespacesAndNewlines)
                if value != clean { preferences.key = clean }
            }
    }

    @ViewBuilder private func readUSBPairing(includeAddress: Bool) -> some View {
        if let requestPairing {
            Button(readingPairing ? text("正在读取…", "Reading…") : text("从 USB 读取配对信息", "Read pairing details from USB")) {
                readingPairing = true
                requestPairing { details in
                    readingPairing = false
                    guard let details else { pairingFailed = true; return }
                    preferences.key = details.key
                    if includeAddress {
                        preferences.viaRelay = !details.relayAddress.isEmpty
                        preferences.address = preferences.viaRelay ? details.relayAddress : details.directAddress
                    }
                }
            }
            .disabled(readingPairing)
        }
    }
}
