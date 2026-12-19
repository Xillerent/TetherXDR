import CryptoKit
import Foundation
import Network
import Security
import UIKit
import VideoToolbox
import WebRTC

private final class WebRTCDecoderFactory: RTCDefaultVideoDecoderFactory {
    override func supportedCodecs() -> [RTCVideoCodecInfo] {
        let codecs = super.supportedCodecs()
        guard VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) else { return codecs }
        return codecs.map { codec in
            guard codec.name == "H264",
                  codec.parameters["profile-level-id"]?.hasPrefix("42e0") == true else { return codec }
            var parameters = codec.parameters
            parameters["profile-level-id"] = "42e034"
            return RTCVideoCodecInfo(name: codec.name, parameters: parameters)
        }
    }
}

/// Preserve every down/up edge across temporary SCTP backpressure. Only a
/// successful send advances the held-state snapshot used by the heartbeat.
struct KeyboardOutbox {
    private(set) var accepted: [UInt8] = []
    private var pending: [[UInt8]] = []
    var needsRetry: Bool { !pending.isEmpty }

    mutating func enqueue(_ keys: [UInt8]) {
        guard keys != (pending.last ?? accepted) else { return }
        // Do not replay an unlimited backlog after a network outage.
        // Release a potentially held key before re-synchronizing.
        if pending.count >= 512 { pending = [[]] }
        if pending.last != keys { pending.append(keys) }
    }

    mutating func flush(_ transmit: ([UInt8]) -> Bool) {
        var count = 0
        for snapshot in pending {
            guard transmit(snapshot) else { break }
            accepted = snapshot
            count += 1
        }
        if count > 0 { pending.removeFirst(count) }
    }
}

/// iPad-side answerer for the authenticated, non-trickle TetherXDR WebRTC session.
/// TXDR packets stay on the reliable data channel; video is delivered as native RTP.
final class WebRTCRemoteClient: NSObject, RTCPeerConnectionDelegate, RTCDataChannelDelegate {
    enum Path: String {
        case lan = "LAN", direct = "Direct UDP", turn = "TURN relay", tailscale = "Tailscale"
    }

    static func localizedStatus(_ message: String, chinese: Bool) -> String {
        guard chinese else { return message }
        if message == "Disconnected" { return "已断开连接" }
        if message == "Invalid pairing key" { return "配对密钥无效" }
        if message == "Waiting for Windows offer" { return "正在等待 Windows 发起连接" }
        if message == "Negotiated; waiting for reliable control channel" { return "协商完成，正在等待可靠控制通道" }
        if message == "Checking ICE path" { return "正在检查 ICE 连接路径" }
        if message == "ICE failed" { return "ICE 连接失败" }
        if message == "ICE disconnected" { return "ICE 已断开" }
        if message == "WebRTC signaling" { return "WebRTC 信令连接中" }
        if message == "Could not create peer connection" { return "无法创建对等连接" }
        if message == "Could not generate a connection request" { return "无法生成连接请求" }
        if message == "Answer submission failed" { return "提交应答失败" }
        if message.hasPrefix("Connected · ") {
            let path = String(message.dropFirst("Connected · ".count))
            let localizedPath: String
            switch path {
            case "LAN": localizedPath = "局域网"
            case "Direct UDP": localizedPath = "UDP 直连"
            case "TURN relay": localizedPath = "TURN 中继"
            case "Tailscale": localizedPath = "Tailscale"
            case "ICE path": localizedPath = "ICE 路径"
            default: return message
            }
            return "已连接 · \(localizedPath)"
        }
        if message.hasPrefix("Reconnecting WebRTC · attempt ") {
            let count = String(message.dropFirst("Reconnecting WebRTC · attempt ".count))
            guard count.range(of: #"^\d+/\d+$"#, options: .regularExpression) != nil else { return message }
            return "正在重新连接 WebRTC · 第 \(count) 次"
        }
        return message
    }

    struct Settings {
        var signalingBaseURL = ""
        var stunURL = "stun:stun.l.google.com:19302"
        var turnURL = ""
        var turnUsername = ""
        var turnPassword = ""
        var forceTurn = false
        var quality = TxdrWebRTCQuality()
    }

    var onStatus: ((Bool, String) -> Void)?
    var onPacket: ((TxdrPacketHeader, Data) -> Void)?
    var onVideoTrack: ((RTCVideoTrack?) -> Void)?
    var onHelloAck: ((TxdrHelloAck) -> Void)?
    var onSetupFailure: ((UInt32, UInt32) -> Void)?
    var onMouseRecenterStatus: ((UInt8) -> Void)?
    var onDisplayTargets: (([TxdrDisplayTarget]) -> Void)?
    var onDisplayTargetStatus: ((TxdrDisplayTargetStatus) -> Void)?
    var onDisplayState: ((TxdrDisplayPowerState) -> Void)?
    var onDesktopCaptureState: ((TxdrDesktopCaptureState) -> Void)?
    var onLinkDiagnostics: ((TxdrLinkDiagnostics) -> Void)?
    var onDisconnectAck: ((Bool) -> Void)?

    private var factory: RTCPeerConnectionFactory?
    private var peer: RTCPeerConnection?
    private var control: RTCDataChannel?
    private var signalingTask: Task<Void, Never>?
    private var sequence: UInt64 = 1
    private var key = Data()
    private var settings = Settings()
    private var backgrounded = false
    private var keyboardTimer: DispatchSourceTimer?
    private var keyboardOutbox = KeyboardOutbox()
    private var keyboardRetry: DispatchWorkItem?
    private var inputTextSequence: UInt64 = 0
    private var pendingText: ((Bool) -> Void)?
    private var textTimeout: DispatchWorkItem?
    private var supportsKeyboard = false
    private var supportsDisplayTargets = false
    private var supportsInputText = false
    private(set) var supportsMouseInput = false
    private var sentMouseButtons: UInt8 = 0
    private var pendingMouseMove: TxdrMouseEvent?
    private var mouseRetry: DispatchWorkItem?
    private(set) var selectedPath: Path?
    private var helloSent = false
    private var helloAcknowledged = false
    private var reconnectEnabled = false
    private var reconnectAttempt = 0
    // The host allows 18 s for ICE/DTLS/SCTP. A shorter watchdog replaces
    // the peer just as a slow TURN route becomes usable. A confirmed failure
    // may still bring the next attempt forward.
    struct ReconnectDeadline {
        static let handshakeTimeout: TimeInterval = 22
        private(set) var due: TimeInterval?
        mutating func schedule(now: TimeInterval, delay: TimeInterval) -> Bool {
            let next = now + delay
            if let due, due <= next { return false }
            due = next
            return true
        }
        mutating func clear() { due = nil }
    }
    private var reconnectDeadline = ReconnectDeadline()
    private var reconnectWork: DispatchWorkItem?
    private var priorVideoPackets: [String: (received: Int64, lost: Int64)] = [:]
    private var priorVideoBytes: (streamID: String, bytes: UInt64, uptime: TimeInterval)?
    private var networkFeedback: TxdrWebRTCNetworkStats?
    private var samplingNetwork = false
    // The negotiated session has a single inbound video track. Difference the
    // counters only across reports for that same inbound RTP stream.
    private struct FrameTimings {
        var streamID: String
        var emitted: Double?
        var bufferSeconds: Double?
        var decoded: Double?
        var decodeSeconds: Double?
    }
    private var priorFrameTimings: FrameTimings?
    private(set) var receiveBufferMs: Double?
    private(set) var videoDecodeMs: Double?
    private(set) var sessionTrafficBytes: UInt64?
    private(set) var roundTripMs: Double?
    private(set) var videoPacketLossPercent: Double?
    private(set) var receivedVideoMbps: Double?

    override init() {
        RTCInitializeSSL()
        super.init()
        factory = RTCPeerConnectionFactory(encoderFactory: RTCDefaultVideoEncoderFactory(),
                                          decoderFactory: WebRTCDecoderFactory())
    }

    private let signalingSession: URLSession = {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.urlCache = nil
        return URLSession(configuration: configuration)
    }()

    func connect(pairingKey: String, settings: Settings) {
        disconnect()
        guard let decodedKey = Self.decodePairingKey(pairingKey) else {
            onStatus?(false, "Invalid pairing key")
            return
        }
        reconnectEnabled = true
        self.key = decodedKey
        self.settings = settings
        backgrounded = false
        signalingTask = Task { @MainActor [weak self] in await self?.runSignaling() }
    }

    func disconnect() {
        reconnectEnabled = false
        reconnectAttempt = 0
        cancelReconnect()
        resetConnection()
        onStatus?(false, "Disconnected")
    }

    private func resetConnection() {
        signalingTask?.cancel()
        signalingTask = nil
        if !keyboardOutbox.accepted.isEmpty { send(type: .inputReset, payload: Data()) }
        clearKeyboard()
        control?.delegate = nil
        control?.close()
        control = nil
        peer?.close()
        peer = nil
        priorVideoPackets.removeAll()
        priorVideoBytes = nil
        networkFeedback = nil
        receivedVideoMbps = nil
        priorFrameTimings = nil
        receiveBufferMs = nil
        videoDecodeMs = nil
        samplingNetwork = false
        sessionTrafficBytes = nil
        roundTripMs = nil
        videoPacketLossPercent = nil
        helloSent = false
        helloAcknowledged = false
        selectedPath = nil
        supportsKeyboard = false
        supportsDisplayTargets = false
        supportsInputText = false
        supportsMouseInput = false
        mouseRetry?.cancel()
        mouseRetry = nil
        pendingMouseMove = nil
        sentMouseButtons = 0
        onVideoTrack?(nil)
        pendingText?(false)
        pendingText = nil
        textTimeout?.cancel()
        textTimeout = nil
    }

    func suspend() {
        send(type: .clientBackground, payload: Data())
        disconnect()
        backgrounded = true
    }

    func sendKeyframeRequest() { send(type: .keyframeReq, payload: Data()) }
    func sendInputReset() {
        clearKeyboard()
        pendingMouseMove = nil
        sentMouseButtons = 0
        send(type: .inputReset, payload: Data())
    }

    func sendMouseEvent(_ event: TxdrMouseEvent) {
        guard supportsMouseInput, let control, control.readyState == .open else { return }
        // Keep the final position when SCTP backs up, even if the pointer stops.
        // Each button transition carries its own position and supersedes older motion.
        if event.buttons == sentMouseButtons, control.bufferedAmount > 512 {
            pendingMouseMove = event
            if mouseRetry == nil {
                let retry = DispatchWorkItem { [weak self] in
                    guard let self else { return }
                    self.mouseRetry = nil
                    if let latest = self.pendingMouseMove { self.sendMouseEvent(latest) }
                }
                mouseRetry = retry
                DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(8), execute: retry)
            }
            return
        }
        pendingMouseMove = nil
        if send(type: .inputMouse, payload: event.encode()) { sentMouseButtons = event.buttons }
    }
    func requestDisplayTargets() { send(type: .displayTargetsRequest, payload: Data()) }
    func sendMouseRelative(_ movement: TxdrMouseDelta) {
        // Keep live movement bounded when the ordered control channel backs up.
        // Each event represents only the current step, so recovery never warps the pointer.
        if hasInputQueueHeadroom { send(type: .inputMouseRelative, payload: movement.encode()) }
    }

    func sendMouseRecenter() { send(type: .inputMouseRecenter, payload: Data()) }

    func sendCursorPresentation(_ mode: UInt8) {
        send(type: .cursorPresentation, payload: Data([mode]))
    }

    func sendMouseMode(_ enabled: Bool) {
        send(type: .inputMouseMode, payload: TxdrMouseMode(enabled: enabled).encode())
    }

    func sendMouseWheel(_ delta: Int16) {
        send(type: .inputMouseWheel, payload: TxdrMouseWheel(delta: delta).encode())
    }

    func selectDisplayTarget(_ selection: TxdrDisplaySelection, requestID: UInt32) {
        send(type: .selectDisplayTarget, payload: selection.encode(requestID: requestID))
    }
    func sendPenEvent(_ event: TxdrPenEvent) {
        // The control channel is reliable and ordered. Once its native send queue
        // grows, enqueueing every Pencil sample only makes the visible cursor
        // trail further behind. Down/up/cancel/hover transitions are tiny and
        // must always pass; continuous movement resumes with the next UIKit sample
        // as soon as the queue drains below the watermark.
        if event.state == 2 && !hasInputQueueHeadroom { return }
        send(type: .inputPen, payload: event.encode())
    }
    func sendTouchBatch(_ points: [TxdrTouchPoint], palmRejected: Bool) {
        // Preserve contact transitions even under backpressure, while dropping
        // only stale movement-only batches from the ordered reliable queue.
        if !points.isEmpty, points.allSatisfy({ $0.state == 2 }), !hasInputQueueHeadroom { return }
        var payload = Data(capacity: 4 + points.count * TxdrProtocol.touchPointSize)
        payload.append(UInt8(min(points.count, 10)))
        payload.append(palmRejected ? 1 : 0)
        payload.appendLE(UInt16(0))
        for point in points.prefix(10) { point.encode(into: &payload) }
        send(type: .inputTouch, payload: payload)
    }

    private var hasInputQueueHeadroom: Bool {
        guard let control, control.readyState == .open else { return true }
        return control.bufferedAmount <= 4096
    }
    func sendClientStats(_ stats: TxdrClientStats) {
        guard let control, control.bufferedAmount <= 4_096 else { return }
        if send(type: .clientStats, payload: stats.encode(webRTCNetwork: networkFeedback)) {
            networkFeedback = nil
        }
    }

    func sampleNetworkStats(completion: @escaping () -> Void) {
        guard let peer, !samplingNetwork else { return }
        samplingNetwork = true
        peer.statistics { [weak self, weak peer] report in
            DispatchQueue.main.async {
                guard let self, let peer, self.peer === peer else { return }
                self.samplingNetwork = false
                self.updateNetworkStats(report)
                completion()
            }
        }
    }

    private func updateNetworkStats(_ report: RTCStatisticsReport) {
        var traffic: UInt64?
        var latency: Double?
        var videoPackets: [String: (received: Int64, lost: Int64)] = [:]
        var receivedInWindow: Int64 = 0
        var lostInWindow: Int64 = 0
        var frameTimings: FrameTimings?
        var videoBytes: (streamID: String, bytes: UInt64, uptime: TimeInterval)?
        let uptime = ProcessInfo.processInfo.systemUptime
        for (id, stats) in report.statistics {
            let values = stats.values
            if stats.type == "transport" {
                if let sent = values["bytesSent"] as? NSNumber, let received = values["bytesReceived"] as? NSNumber {
                    traffic = (traffic ?? 0) + sent.uint64Value + received.uint64Value
                }
                if let pairID = values["selectedCandidatePairId"] as? String,
                   let pair = report.statistics[pairID] {
                    latency = (pair.values["currentRoundTripTime"] as? NSNumber).map { $0.doubleValue * 1_000 }
                    let local = (pair.values["localCandidateId"] as? String).flatMap { report.statistics[$0] }
                    let remote = (pair.values["remoteCandidateId"] as? String).flatMap { report.statistics[$0] }
                    if let local = local?.values, let remote = remote?.values {
                        selectedPath = Self.classifyPath(
                            localType: local["candidateType"] as? String, remoteType: remote["candidateType"] as? String,
                            localAddress: (local["address"] ?? local["ip"]) as? String,
                            remoteAddress: (remote["address"] ?? remote["ip"]) as? String) ?? selectedPath
                    }
                }
            } else if stats.type == "inbound-rtp", values["kind"] as? String == "video",
                      let received = (values["packetsReceived"] as? NSNumber)?.int64Value,
                      let lost = (values["packetsLost"] as? NSNumber)?.int64Value {
                if let previous = priorVideoPackets[id], received >= previous.received {
                    receivedInWindow += received - previous.received
                    lostInWindow += max(0, lost - previous.lost)
                }
                videoPackets[id] = (received, lost)
                if let bytes = values["bytesReceived"] as? NSNumber {
                    videoBytes = (id, bytes.uint64Value, uptime)
                }
                if let decoded = (values["framesDecoded"] as? NSNumber)?.doubleValue, decoded > 0 {
                    frameTimings = FrameTimings(streamID: id,
                        emitted: (values["jitterBufferEmittedCount"] as? NSNumber)?.doubleValue,
                        bufferSeconds: (values["jitterBufferDelay"] as? NSNumber)?.doubleValue,
                        decoded: decoded, decodeSeconds: (values["totalDecodeTime"] as? NSNumber)?.doubleValue)
                }
            }
        }
        sessionTrafficBytes = traffic.map { max(sessionTrafficBytes ?? 0, $0) } ?? sessionTrafficBytes
        roundTripMs = latency
        priorVideoPackets = videoPackets
        let expectedInWindow = receivedInWindow + lostInWindow
        videoPacketLossPercent = expectedInWindow > 0 ? Double(lostInWindow) / Double(expectedInWindow) * 100 : nil
        func meanMs(_ seconds: KeyPath<FrameTimings, Double?>, per frames: KeyPath<FrameTimings, Double?>) -> Double? {
            guard let now = frameTimings, let prior = priorFrameTimings, now.streamID == prior.streamID,
                  let s1 = now[keyPath: seconds], let s0 = prior[keyPath: seconds], s1 >= s0,
                  let f1 = now[keyPath: frames], let f0 = prior[keyPath: frames], f1 > f0 else { return nil }
            return (s1 - s0) * 1000 / (f1 - f0)
        }
        receiveBufferMs = meanMs(\.bufferSeconds, per: \.emitted)
        videoDecodeMs = meanMs(\.decodeSeconds, per: \.decoded)
        priorFrameTimings = frameTimings
        receivedVideoMbps = nil
        if let current = videoBytes, let previous = priorVideoBytes,
           current.streamID == previous.streamID, current.bytes >= previous.bytes,
           current.uptime > previous.uptime {
            receivedVideoMbps = Double(current.bytes - previous.bytes) * 8 / (current.uptime - previous.uptime) / 1_000_000
        }
        priorVideoBytes = videoBytes
        networkFeedback = TxdrWebRTCNetworkStats(
            rttUs: Self.feedbackField(roundTripMs, multiplier: 1_000),
            videoLossPpm: Self.feedbackField(videoPacketLossPercent, multiplier: 10_000, missing: UInt32.max),
            receivedVideoKbps: Self.feedbackField(receivedVideoMbps, multiplier: 1_000),
            jitterBufferUs: Self.feedbackField(receiveBufferMs, multiplier: 1_000))
    }

    private static func feedbackField(_ value: Double?, multiplier: Double, missing: UInt32 = 0) -> UInt32 {
        guard let value, value.isFinite, value >= 0 else { return missing }
        return UInt32(min((value * multiplier).rounded(), Double(UInt32.max - 1)))
    }
    func disconnectDisplay(completion: @escaping (Bool) -> Void) {
        onDisconnectAck = completion
        send(type: .hostDisconnectReq, payload: Data())
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { [weak self] in
            guard let callback = self?.onDisconnectAck else { return }
            self?.onDisconnectAck = nil
            callback(false)
        }
    }

    private func clearKeyboard() {
        keyboardRetry?.cancel()
        keyboardRetry = nil
        keyboardTimer?.cancel()
        keyboardTimer = nil
        keyboardOutbox = KeyboardOutbox()
    }

    func sendKeyboardState(_ usages: [UInt8]) {
        guard supportsKeyboard, !backgrounded, usages.count <= TxdrProtocol.virtualKeyboardKeyCount else { return }
        keyboardOutbox.enqueue(usages)
        flushKeyboard()
    }

    private func flushKeyboard() {
        guard supportsKeyboard, !backgrounded else { return }
        keyboardOutbox.flush { keys in
            send(type: .inputKeyboard, payload: Data(keys))
        }
        if keyboardOutbox.needsRetry {
            guard keyboardRetry == nil else { return }
            let retry = DispatchWorkItem { [weak self] in
                self?.keyboardRetry = nil
                self?.flushKeyboard()
            }
            keyboardRetry = retry
            DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(4), execute: retry)
            return
        }
        keyboardRetry?.cancel()
        keyboardRetry = nil
        if keyboardOutbox.accepted.isEmpty {
            keyboardTimer?.cancel()
            keyboardTimer = nil
        } else if keyboardTimer == nil {
            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now() + .milliseconds(500), repeating: .milliseconds(500))
            timer.setEventHandler { [weak self] in
                guard let self, !self.keyboardOutbox.needsRetry, !self.keyboardOutbox.accepted.isEmpty else { return }
                self.send(type: .inputKeyboard, payload: Data(self.keyboardOutbox.accepted))
            }
            keyboardTimer = timer
            timer.resume()
        }
    }

    func sendText(_ value: String, completion: @escaping (Bool) -> Void) {
        let payload = Data(value.utf8)
        guard supportsInputText, !payload.isEmpty, payload.count <= TxdrProtocol.maxInputTextBytes,
              !payload.contains(0), pendingText == nil else { completion(false); return }
        pendingText = completion
        inputTextSequence = sequence
        let timeout = DispatchWorkItem { [weak self] in self?.finishText(false) }
        textTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 4, execute: timeout)
        if !send(type: .inputText, payload: payload) { finishText(false) }
    }

    private func finishText(_ accepted: Bool) {
        textTimeout?.cancel()
        textTimeout = nil
        let callback = pendingText
        pendingText = nil
        callback?(accepted)
    }

    private func makePeer() throws -> RTCPeerConnection {
        let configuration = RTCConfiguration()
        configuration.sdpSemantics = .unifiedPlan
        configuration.iceTransportPolicy = settings.forceTurn ? .relay : .all
        var servers: [RTCIceServer] = []
        if !settings.forceTurn, !settings.stunURL.isEmpty {
            servers.append(RTCIceServer(urlStrings: [settings.stunURL]))
        }
        if !settings.turnURL.isEmpty {
            servers.append(RTCIceServer(urlStrings: [settings.turnURL], username: settings.turnUsername,
                                        credential: settings.turnPassword))
        }
        configuration.iceServers = servers
        guard let factory, let peer = factory.peerConnection(with: configuration, constraints: RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil), delegate: self) else {
            throw NSError(domain: "TetherXDR.WebRTC", code: 1, userInfo: [NSLocalizedDescriptionKey: "Could not create peer connection"])
        }
        self.peer = peer
        return peer
    }

    @MainActor private func runSignaling() async {
        do {
            let base = try validatedBaseURL(settings.signalingBaseURL)
            let room = Self.hmac(key: key, message: Data("TetherXDR WebRTC room v1".utf8)).hex
            let nonce = try Self.randomNonce().hex
            var request = URLRequest(url: base.appending(path: "/v1/rooms/\(room)/request"))
            request.httpMethod = "PUT"
            request.httpBody = Data(nonce.utf8)
            request.timeoutInterval = 10
            let (_, response) = try await signalingSession.data(for: request)
            try Task.checkCancellation()
            guard (response as? HTTPURLResponse)?.statusCode == 204 else { throw Self.error("Room request failed") }
            onStatus?(false, "Waiting for Windows offer")

            let offerData: Data
            let offerURL = base.appending(path: "/v1/rooms/\(room)/\(nonce)/offer")
            var found: Data?
            for _ in 0..<120 {
                try Task.checkCancellation()
                var poll = URLRequest(url: offerURL)
                poll.timeoutInterval = 5
                let (body, response) = try await signalingSession.data(for: poll)
                let code = (response as? HTTPURLResponse)?.statusCode ?? 0
                if code == 200 { found = body; break }
                guard code == 404 else { throw Self.error("Offer poll failed (HTTP \(code))") }
                try await Task.sleep(for: .milliseconds(500))
            }
            guard let found else { throw Self.error("Timed out waiting for Windows offer") }
            offerData = found
            let sdp = try authenticatedSDP(offerData, kind: "offer", nonce: nonce)
            try Task.checkCancellation()
            let peer = try makePeer()
            let offer = RTCSessionDescription(type: .offer, sdp: sdp)
            try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
                peer.setRemoteDescription(offer) { error in
                    if let error { continuation.resume(throwing: error) }
                    else { continuation.resume() }
                }
            }
            try Task.checkCancellation()
            let constraints = RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil)
            let answer: RTCSessionDescription = try await withCheckedThrowingContinuation { continuation in
                peer.answer(for: constraints) { description, error in
                    if let error { continuation.resume(throwing: error) }
                    else if let description { continuation.resume(returning: description) }
                    else { continuation.resume(throwing: Self.error("Could not create SDP answer")) }
                }
            }
            try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
                peer.setLocalDescription(answer) { error in
                    if let error { continuation.resume(throwing: error) }
                    else { continuation.resume() }
                }
            }
            try await waitForICEGathering(peer)
            try Task.checkCancellation()
            guard let local = peer.localDescription?.sdp else { throw Self.error("Missing local answer") }
            let body = authenticatedEnvelope(local, kind: "answer", nonce: nonce)
            var answerRequest = URLRequest(url: base.appending(path: "/v1/rooms/\(room)/\(nonce)/answer"))
            answerRequest.httpMethod = "PUT"
            answerRequest.httpBody = body
            answerRequest.timeoutInterval = 10
            let (_, answerResponse) = try await signalingSession.data(for: answerRequest)
            try Task.checkCancellation()
            guard self.peer === peer else { return }
            guard (answerResponse as? HTTPURLResponse)?.statusCode == 204 else { throw Self.error("Answer submission failed") }
            if !helloAcknowledged {
                onStatus?(false, "Negotiated; waiting for reliable control channel")
                scheduleReconnect(after: ReconnectDeadline.handshakeTimeout)
            }
        } catch is CancellationError {
            return
        } catch {
            guard !Task.isCancelled else { return }
            onStatus?(false, error.localizedDescription)
            scheduleReconnect(after: reconnectBackoff)
        }
    }

    private func validatedBaseURL(_ value: String) throws -> URL {
        guard let url = URL(string: value.trimmingCharacters(in: .whitespacesAndNewlines)),
              let scheme = url.scheme?.lowercased(), let host = url.host, !host.isEmpty,
              url.user == nil, url.password == nil, url.query == nil, url.fragment == nil else {
            throw Self.error("Invalid signaling URL")
        }
        let bytes = IPv4Address(host).map { Array($0.rawValue) }
        let privateIPv4 = bytes.map {
            $0[0] == 10 || ($0[0] == 192 && $0[1] == 168) || ($0[0] == 172 && (16...31).contains($0[1]))
        } ?? false
        let local = host == "localhost" || host == "::1" || host == "127.0.0.1" || privateIPv4
        guard scheme == "https" || (scheme == "http" && local) else {
            throw Self.error("Public signaling URLs must use HTTPS")
        }
        return url
    }

    private func authenticatedSDP(_ envelope: Data, kind: String, nonce: String) throws -> String {
        guard let split = envelope.range(of: Data("\n".utf8)),
              let second = envelope.range(of: Data("\n".utf8), in: split.upperBound..<envelope.endIndex),
              envelope[..<split.lowerBound] == Data("v1".utf8) else { throw Self.error("Malformed signal envelope") }
        let tag = Data(envelope[split.upperBound..<second.lowerBound])
        let sdpBytes = Data(envelope[second.upperBound...])
        let expected = Self.hmac(key: key, message: Data("TetherXDR WebRTC signal v1\n\(nonce)\n\(kind)\n".utf8) + sdpBytes).hex
        let expectedBytes = Data(expected.utf8)
        guard tag.count == expectedBytes.count,
              tag.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }) else {
            throw Self.error("Signal authentication failed")
        }
        var difference: UInt8 = 0
        for (actual, expectedByte) in zip(tag, expectedBytes) { difference |= actual ^ expectedByte }
        guard difference == 0 else { throw Self.error("Signal authentication failed") }
        guard let sdp = String(data: sdpBytes, encoding: .utf8), !sdp.isEmpty else { throw Self.error("Invalid SDP UTF-8") }
        return sdp
    }

    private func authenticatedEnvelope(_ sdp: String, kind: String, nonce: String) -> Data {
        let bytes = Data(sdp.utf8)
        let tag = Self.hmac(key: key, message: Data("TetherXDR WebRTC signal v1\n\(nonce)\n\(kind)\n".utf8) + bytes).hex
        return Data("v1\n\(tag)\n".utf8) + bytes
    }

    @MainActor private func waitForICEGathering(_ peer: RTCPeerConnection) async throws {
        let deadline = ContinuousClock.now + .seconds(20)
        while self.peer === peer, peer.iceGatheringState != .complete {
            try Task.checkCancellation()
            guard ContinuousClock.now < deadline else { throw Self.error("ICE gathering timed out") }
            try await Task.sleep(for: .milliseconds(100))
        }
        guard self.peer === peer else { throw CancellationError() }
    }

    @discardableResult private func send(type: TxdrPacketType, payload: Data) -> Bool {
        guard !backgrounded, let control, control.readyState == .open else { return false }
        var packet = TxdrPacketHeader(type: type, payloadSize: UInt32(payload.count), seqId: sequence,
                                      timestampUs: MonotonicClock.nowMicros()).encode()
        sequence &+= 1
        packet.append(payload)
        return control.sendData(RTCDataBuffer(data: packet, isBinary: true))
    }

    private func receive(_ data: Data) {
        guard let header = TxdrPacketHeader(data: data), header.version == TxdrProtocol.version,
              data.count == TxdrProtocol.headerSize + Int(header.payloadSize) else { return }
        let payload = Data(data.dropFirst(TxdrProtocol.headerSize))
        guard let type = TxdrPacketType(rawValue: header.type) else { return }
        switch type {
        case .helloAck:
            guard let ack = TxdrHelloAck(data: payload, headerFlags: header.flags) else { return }
            helloAcknowledged = true
            if selectedPath == nil {
                if ack.transportActive == 5 { selectedPath = .direct }
                if ack.transportActive == 6 { selectedPath = .turn }
            }
            reconnectEnabled = true
            reconnectAttempt = 0
            cancelReconnect()
            supportsKeyboard = ack.supportsVirtualKeyboard
            supportsDisplayTargets = ack.supportsDisplayTargets
            supportsInputText = ack.supportsInputText
            supportsMouseInput = ack.supportsMouseInput
            onHelloAck?(ack)
            onStatus?(true, "Connected · \(icePathLabel)")
        case .setupStatus:
            if payload.count == 8 { onSetupFailure?(payload.readLE(UInt32.self, at: 0), payload.readLE(UInt32.self, at: 4)) }
        case .displayTargets:
            if supportsDisplayTargets, let targets = TxdrDisplayTarget.decodeList(payload) { onDisplayTargets?(targets) }
        case .displayTargetStatus:
            if supportsDisplayTargets, let status = TxdrDisplayTargetStatus(data: payload) { onDisplayTargetStatus?(status) }
        case .displayState:
            if let first = payload.first, let state = TxdrDisplayPowerState(rawValue: first) { onDisplayState?(state) }
        case .desktopCapturePaused:
            if let state = TxdrDesktopCaptureState(payload: payload) { onDesktopCaptureState?(state) }
        case .linkDiagnostics:
            if let diagnostics = TxdrLinkDiagnostics(data: payload) { onLinkDiagnostics?(diagnostics) }
        case .mouseRecenterStatus:
            if payload.count == 1 { onMouseRecenterStatus?(payload[payload.startIndex]) }
        case .inputTextResult:
            if payload.count == 9, payload.readLE(UInt64.self, at: 0) == inputTextSequence { finishText(payload[payload.startIndex + 8] == 0) }
        case .hostDisconnectAck:
            if payload.count == 4, onDisconnectAck != nil {
                let callback = onDisconnectAck
                onDisconnectAck = nil
                let removed = payload.readLE(UInt16.self, at: 0) == 0
                disconnect()
                callback?(removed)
            }
        case .ping:
            guard payload.count >= TxdrProtocol.pingPongSize else { return }
            var pong = Data(capacity: TxdrProtocol.pingPongSize)
            pong.appendLE(payload.readLE(UInt64.self, at: 0))
            pong.appendLE(MonotonicClock.nowMicros())
            pong.appendLE(MonotonicClock.nowMicros())
            send(type: .pong, payload: pong)
        default: break
        }
        onPacket?(header, payload)
    }

    private var icePathLabel: String {
        selectedPath?.rawValue ?? "ICE path"
    }

    static func classifyPath(localType: String?, remoteType: String?, localAddress: String?, remoteAddress: String?) -> Path? {
        if localType == "relay" || remoteType == "relay" { return .turn }
        guard localType != nil, remoteType != nil else { return nil }
        let local = localAddress.flatMap(IPv4Address.init).map { Array($0.rawValue) }
        let remote = remoteAddress.flatMap(IPv4Address.init).map { Array($0.rawValue) }
        if let local, let remote {
            func inTailscaleRange(_ bytes: [UInt8]) -> Bool { bytes[0] == 100 && (64...127).contains(bytes[1]) }
            if inTailscaleRange(local), inTailscaleRange(remote) { return .tailscale }
            let privateLAN = local[0] == 10 || (local[0] == 192 && local[1] == 168) ||
                (local[0] == 172 && (16...31).contains(local[1]))
            if localType == "host", remoteType == "host", privateLAN,
               local.prefix(3).elementsEqual(remote.prefix(3)) { return .lan }
        }
        return .direct
    }

    private var reconnectBackoff: TimeInterval { min(8, pow(2, Double(max(0, reconnectAttempt - 1)))) }

    private func cancelReconnect() {
        reconnectWork?.cancel()
        reconnectWork = nil
        reconnectDeadline.clear()
    }

    private func scheduleReconnect(after delay: TimeInterval) {
        guard reconnectEnabled, !backgrounded, reconnectAttempt < 6,
              reconnectDeadline.schedule(now: ProcessInfo.processInfo.systemUptime, delay: delay) else { return }
        reconnectWork?.cancel()
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.reconnectWork = nil
            self.reconnectDeadline.clear()
            guard self.reconnectEnabled, !self.backgrounded else { return }
            self.reconnectAttempt += 1
            self.resetConnection()
            self.onStatus?(false, "Reconnecting WebRTC · attempt \(self.reconnectAttempt)/6")
            self.signalingTask = Task { @MainActor [weak self] in await self?.runSignaling() }
        }
        reconnectWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    private static func decodePairingKey(_ text: String) -> Data? {
        let clean = text.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard clean.utf8.count == 64, clean.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }) else { return nil }
        var data = Data(capacity: 32)
        var index = clean.startIndex
        for _ in 0..<32 {
            let next = clean.index(index, offsetBy: 2)
            guard let byte = UInt8(clean[index..<next], radix: 16) else { return nil }
            data.append(byte)
            index = next
        }
        return data
    }

    private static func hmac(key: Data, message: Data) -> Data {
        Data(HMAC<SHA256>.authenticationCode(for: message, using: SymmetricKey(data: key)))
    }
    private static func randomNonce() throws -> Data {
        var bytes = Data(count: 16)
        let status = bytes.withUnsafeMutableBytes {
            SecRandomCopyBytes(kSecRandomDefault, $0.count, $0.baseAddress!)
        }
        guard status == errSecSuccess else { throw error("Could not generate a connection request") }
        return bytes
    }
    private static func error(_ message: String) -> NSError { NSError(domain: "TetherXDR.WebRTC", code: 2, userInfo: [NSLocalizedDescriptionKey: message]) }
    private func reportICE() {
        let state = peer?.iceConnectionState
        if state == .disconnected { scheduleReconnect(after: 2) }
        if state == .failed || state == .closed { scheduleReconnect(after: reconnectBackoff) }
        // The authenticated, reliable control channel can remain open while
        // ICE checks another candidate. Preserve in-progress touches in that window.
        if helloAcknowledged, control?.readyState == .open,
           state != .failed, state != .closed {
            if state == .connected || state == .completed { cancelReconnect() }
            onStatus?(true, "Connected · \(icePathLabel)")
            return
        }
        let label: String
        switch state {
        case .connected, .completed: label = "Connected · \(icePathLabel)"
        case .checking: label = "Checking ICE path"
        case .failed: label = "ICE failed"
        case .disconnected: label = "ICE disconnected"
        default: label = "WebRTC signaling"
        }
        onStatus?(false, label)
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange stateChanged: RTCSignalingState) { }
    func peerConnection(_ peerConnection: RTCPeerConnection, didAdd stream: RTCMediaStream) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection, let track = stream.videoTracks.first else { return }
            self.onVideoTrack?(track)
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didAdd rtpReceiver: RTCRtpReceiver, streams: [RTCMediaStream]) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection, let track = rtpReceiver.track as? RTCVideoTrack else { return }
            self.onVideoTrack?(track)
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove stream: RTCMediaStream) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection else { return }
            self.onVideoTrack?(nil)
        }
    }
    func peerConnectionShouldNegotiate(_ peerConnection: RTCPeerConnection) { }
    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceConnectionState) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection else { return }
            self.reportICE()
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceGatheringState) { }
    func peerConnection(_ peerConnection: RTCPeerConnection, didGenerate candidate: RTCIceCandidate) { }
    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove candidates: [RTCIceCandidate]) { }
    func peerConnection(_ peerConnection: RTCPeerConnection, didOpen dataChannel: RTCDataChannel) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection,
                  dataChannel.label == "txdr-control", dataChannel.isOrdered, dataChannel.isReliable else {
                dataChannel.close()
                return
            }
            self.control?.delegate = nil
            self.control?.close()
            self.control = dataChannel
            dataChannel.delegate = self
            self.startControlIfReady(dataChannel)
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didChange state: RTCPeerConnectionState) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection else { return }
            self.reportICE()
        }
    }
    func peerConnection(_ peerConnection: RTCPeerConnection, didChangeLocalCandidate local: RTCIceCandidate,
                        remoteCandidate remote: RTCIceCandidate, lastReceivedMs: Int, changeReason: String) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.peer === peerConnection else { return }
            let localFields = local.sdp.split(separator: " ")
            let remoteFields = remote.sdp.split(separator: " ")
            if localFields.count >= 8, remoteFields.count >= 8 {
                self.selectedPath = Self.classifyPath(localType: String(localFields[7]), remoteType: String(remoteFields[7]),
                    localAddress: String(localFields[4]), remoteAddress: String(remoteFields[4])) ?? self.selectedPath
            }
            self.reportICE()
        }
    }

    func dataChannelDidChangeState(_ dataChannel: RTCDataChannel) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.control === dataChannel else { return }
            self.startControlIfReady(dataChannel)
            if dataChannel.readyState == .closed {
                self.onStatus?(false, "Disconnected")
                self.scheduleReconnect(after: self.reconnectBackoff)
            }
        }
    }

    private func startControlIfReady(_ dataChannel: RTCDataChannel) {
        guard control === dataChannel, dataChannel.readyState == .open, !helloSent else { return }
        helloSent = true
        let screen = UIScreen.main
        let native = screen.nativeBounds
        let request = TxdrHelloReq(nativeWidth: UInt16(max(native.width, native.height)),
                                   nativeHeight: UInt16(min(native.width, native.height)),
                                   maxRefreshHz: UInt16(screen.maximumFramesPerSecond),
                                   scaleX100: UInt16((screen.nativeScale * 100).rounded()),
                                   capabilityFlags: 0x3F | TxdrHelloReq.webRTCImmediatePlayoutCapability,
                                   edrHeadroomX100: UInt32((screen.potentialEDRHeadroom * 100).rounded()),
                                   deviceName: UIDevice.current.name)
        send(type: .helloReq, payload: request.encode(webRTCQuality: settings.quality))
    }

    func dataChannel(_ dataChannel: RTCDataChannel, didReceiveMessageWith buffer: RTCDataBuffer) {
        guard buffer.isBinary else { return }
        DispatchQueue.main.async { [weak self] in
            guard let self, self.control === dataChannel else { return }
            self.receive(buffer.data)
        }
    }
}

private extension Data {
    var hex: String { map { String(format: "%02x", $0) }.joined() }
}
