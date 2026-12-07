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

/// iPad-side answerer for the authenticated, non-trickle TetherXDR WebRTC session.
/// TXDR packets stay on the reliable data channel; video is delivered as native RTP.
final class WebRTCRemoteClient: NSObject, RTCPeerConnectionDelegate, RTCDataChannelDelegate {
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
    var onHostCursor: ((TxdrHostCursor?) -> Void)?
    var onHostCursorImage: ((TxdrHostCursorImage) -> Void)?
    var onHostCursorPosition: ((TxdrHostCursorPosition) -> Void)?
    var onHostCursorReset: (() -> Void)?
    private enum CursorLocation {
        case legacy(TxdrHostCursor)
        case native(TxdrHostCursorPosition)
    }
    private struct CursorUpdates {
        var image: TxdrHostCursorImage?
        var location: CursorLocation?
    }
    private let cursorLock = NSLock()
    private var pendingHostCursors: [ObjectIdentifier: CursorUpdates] = [:]
    private var cursorWatchdog: DispatchSourceTimer?
    private var lastVisibleCursorTime: DispatchTime = .now()
    var onHelloAck: ((TxdrHelloAck) -> Void)?
    var onDisplayTargets: (([TxdrDisplayTarget]) -> Void)?
    var onDisplayTargetStatus: ((TxdrDisplayTargetStatus) -> Void)?
    var onDisplayState: ((TxdrDisplayPowerState) -> Void)?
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
    private var heldKeyboard: [UInt8] = []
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
    private var selectedICEPath = "ICE path"
    private var helloSent = false
    private var helloAcknowledged = false
    private var priorVideoPackets: [String: (received: Int64, lost: Int64)] = [:]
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

    override init() {
        RTCInitializeSSL()
        super.init()
        factory = RTCPeerConnectionFactory(encoderFactory: RTCDefaultVideoEncoderFactory(),
                                          decoderFactory: WebRTCDecoderFactory())
    }

    func connect(pairingKey: String, settings: Settings) {
        disconnect()
        guard let decodedKey = Self.decodePairingKey(pairingKey) else {
            onStatus?(false, "Invalid pairing key")
            return
        }
        self.key = decodedKey
        self.settings = settings
        backgrounded = false
        signalingTask = Task { @MainActor [weak self] in await self?.runSignaling() }
    }

    func disconnect() {
        signalingTask?.cancel()
        signalingTask = nil
        keyboardTimer?.cancel()
        keyboardTimer = nil
        if !heldKeyboard.isEmpty { send(type: .inputReset, payload: Data()) }
        heldKeyboard.removeAll()
        control?.delegate = nil
        control?.close()
        control = nil
        peer?.close()
        peer = nil
        priorVideoPackets.removeAll()
        priorFrameTimings = nil
        receiveBufferMs = nil
        videoDecodeMs = nil
        samplingNetwork = false
        sessionTrafficBytes = nil
        roundTripMs = nil
        videoPacketLossPercent = nil
        helloSent = false
        helloAcknowledged = false
        selectedICEPath = "ICE path"
        supportsKeyboard = false
        supportsDisplayTargets = false
        supportsInputText = false
        supportsMouseInput = false
        mouseRetry?.cancel()
        mouseRetry = nil
        pendingMouseMove = nil
        sentMouseButtons = 0
        onVideoTrack?(nil)
        resetHostCursor()
        pendingText?(false)
        pendingText = nil
        textTimeout?.cancel()
        textTimeout = nil
        onStatus?(false, "Disconnected")
    }

    func suspend() {
        send(type: .clientBackground, payload: Data())
        disconnect()
        backgrounded = true
    }

    func sendKeyframeRequest() { send(type: .keyframeReq, payload: Data()) }
    func sendInputReset() {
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
    func sendClientStats(_ stats: TxdrClientStats) { send(type: .clientStats, payload: stats.encode()) }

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
        for (id, stats) in report.statistics {
            let values = stats.values
            if stats.type == "transport" {
                if let sent = values["bytesSent"] as? NSNumber, let received = values["bytesReceived"] as? NSNumber {
                    traffic = (traffic ?? 0) + sent.uint64Value + received.uint64Value
                }
                if let pairID = values["selectedCandidatePairId"] as? String,
                   let rtt = report.statistics[pairID]?.values["currentRoundTripTime"] as? NSNumber {
                    latency = rtt.doubleValue * 1_000
                }
            } else if stats.type == "inbound-rtp", values["kind"] as? String == "video",
                      let received = (values["packetsReceived"] as? NSNumber)?.int64Value,
                      let lost = (values["packetsLost"] as? NSNumber)?.int64Value {
                if let previous = priorVideoPackets[id], received >= previous.received {
                    receivedInWindow += received - previous.received
                    lostInWindow += max(0, lost - previous.lost)
                }
                videoPackets[id] = (received, lost)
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

    func sendKeyboardState(_ usages: [UInt8]) {
        guard supportsKeyboard, usages.count <= TxdrProtocol.virtualKeyboardKeyCount,
              usages != heldKeyboard else { return }
        heldKeyboard = usages
        send(type: .inputKeyboard, payload: Data(usages))
        keyboardTimer?.cancel()
        keyboardTimer = nil
        if !usages.isEmpty {
            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now() + .milliseconds(500), repeating: .milliseconds(500))
            timer.setEventHandler { [weak self] in
                guard let self, !self.heldKeyboard.isEmpty else { return }
                self.send(type: .inputKeyboard, payload: Data(self.heldKeyboard))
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
        send(type: .inputText, payload: payload)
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
            let (_, response) = try await URLSession.shared.data(for: request)
            guard (response as? HTTPURLResponse)?.statusCode == 204 else { throw Self.error("Room request failed") }
            onStatus?(false, "Waiting for Windows offer")

            let offerData: Data
            let offerURL = base.appending(path: "/v1/rooms/\(room)/\(nonce)/offer")
            var found: Data?
            for _ in 0..<120 {
                try Task.checkCancellation()
                var poll = URLRequest(url: offerURL)
                poll.timeoutInterval = 5
                let (body, response) = try await URLSession.shared.data(for: poll)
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
            let (_, answerResponse) = try await URLSession.shared.data(for: answerRequest)
            guard (answerResponse as? HTTPURLResponse)?.statusCode == 204 else { throw Self.error("Answer submission failed") }
            if !helloAcknowledged { onStatus?(false, "Negotiated · waiting for reliable control channel") }
        } catch is CancellationError {
            return
        } catch {
            onStatus?(false, error.localizedDescription)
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
            guard let ack = TxdrHelloAck(data: payload) else { return }
            helloAcknowledged = true
            if ack.transportActive == 5 { selectedICEPath = "Direct UDP" }
            if ack.transportActive == 6 { selectedICEPath = "TURN relay" }
            supportsKeyboard = ack.supportsVirtualKeyboard
            supportsDisplayTargets = ack.supportsDisplayTargets
            supportsInputText = ack.supportsInputText
            supportsMouseInput = ack.supportsMouseInput
            onHelloAck?(ack)
            onStatus?(true, "Connected · \(icePathLabel)")
        case .displayTargets:
            if supportsDisplayTargets, let targets = TxdrDisplayTarget.decodeList(payload) { onDisplayTargets?(targets) }
        case .displayTargetStatus:
            if supportsDisplayTargets, let status = TxdrDisplayTargetStatus(data: payload) { onDisplayTargetStatus?(status) }
        case .displayState:
            if let first = payload.first, let state = TxdrDisplayPowerState(rawValue: first) { onDisplayState?(state) }
        case .linkDiagnostics:
            if let diagnostics = TxdrLinkDiagnostics(data: payload) { onLinkDiagnostics?(diagnostics) }
        case .inputTextResult:
            if payload.count == 9, payload.readLE(UInt64.self, at: 0) == inputTextSequence { finishText(payload[payload.startIndex + 8] == 0) }
        case .hostDisconnectAck:
            if payload.count == 4 {
                let callback = onDisconnectAck
                onDisconnectAck = nil
                callback?(payload.readLE(UInt16.self, at: 0) == 0)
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
        selectedICEPath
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
        // The authenticated, reliable control channel can remain open while
        // ICE checks another candidate. Preserve in-progress touches in that window.
        if helloAcknowledged, control?.readyState == .open,
           state != .failed, state != .closed {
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
            if self.control === dataChannel { return }
            if let previous = self.control {
                previous.delegate = nil
                previous.close()
                self.helloSent = false
                self.helloAcknowledged = false
                self.resetHostCursor()
            }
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
            self.selectedICEPath = local.sdp.localizedCaseInsensitiveContains(" typ relay") ||
                remote.sdp.localizedCaseInsensitiveContains(" typ relay") ? "TURN relay" : "Direct UDP"
            self.reportICE()
        }
    }

    func dataChannelDidChangeState(_ dataChannel: RTCDataChannel) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.control === dataChannel else { return }
            self.startControlIfReady(dataChannel)
            if dataChannel.readyState == .closed {
                self.resetHostCursor()
                self.onStatus?(false, "Disconnected")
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
                                   capabilityFlags: 0x3F | TxdrHelloReq.webRTCImmediatePlayoutCapability |
                                                    TxdrHelloReq.webRTCCursorOverlayCapability |
                                                    TxdrHelloReq.webRTCNativeCursorCapability,
                                   edrHeadroomX100: UInt32((screen.potentialEDRHeadroom * 100).rounded()),
                                   deviceName: UIDevice.current.name)
        send(type: .helloReq, payload: request.encode(webRTCQuality: settings.quality))
    }

    // Main queue only. One timer covers the whole visible interval; motion
    // changes its deadline without allocating a timer for each cursor sample.
    private func updateCursorWatchdog(visible: Bool) {
        guard visible else {
            cursorWatchdog?.cancel()
            cursorWatchdog = nil
            return
        }
        lastVisibleCursorTime = .now()
        guard cursorWatchdog == nil else { return }
        let timer = DispatchSource.makeTimerSource(queue: .main)
        cursorWatchdog = timer
        timer.setEventHandler { [weak self] in
            guard let self else { return }
            let deadline = self.lastVisibleCursorTime + .milliseconds(1100)
            if DispatchTime.now() >= deadline {
                self.onHostCursor?(nil)
                self.updateCursorWatchdog(visible: false)
            } else {
                self.cursorWatchdog?.schedule(deadline: deadline)
            }
        }
        timer.schedule(deadline: lastVisibleCursorTime + .milliseconds(1100))
        timer.resume()
    }

    private func resetHostCursor() {
        updateCursorWatchdog(visible: false)
        onHostCursor?(nil)
        onHostCursorReset?()
    }

    private func queueCursorUpdate(_ data: Data, on channel: RTCDataChannel) -> Bool {
        guard let header = TxdrPacketHeader(data: data),
              let type = TxdrPacketType(rawValue: header.type),
              type == .hostCursor || type == .hostCursorPosition || type == .hostCursorImage else { return false }
        guard header.version == TxdrProtocol.version,
              data.count == TxdrProtocol.headerSize + Int(header.payloadSize),
              Int(header.payloadSize) <= TxdrHostCursorImage.maxPayloadSize else { return true }
        let payload = data.dropFirst(TxdrProtocol.headerSize)
        var image: TxdrHostCursorImage?
        var location: CursorLocation?
        switch type {
        case .hostCursorImage:
            guard let next = TxdrHostCursorImage(data: payload) else { return true }
            image = next
        case .hostCursorPosition:
            guard let next = TxdrHostCursorPosition(data: payload) else { return true }
            location = .native(next)
        case .hostCursor:
            guard let next = TxdrHostCursor(data: payload) else { return true }
            location = .legacy(next)
        default: return false
        }

        // A queued location may be replaced, but install the corresponding image
        // first even if several packets arrived while the main queue was busy.
        let id = ObjectIdentifier(channel)
        cursorLock.lock()
        let schedule = pendingHostCursors[id] == nil
        if let image {
            pendingHostCursors[id] = CursorUpdates(image: image, location: nil)
        } else {
            pendingHostCursors[id, default: CursorUpdates()].location = location
        }
        cursorLock.unlock()
        if schedule {
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.cursorLock.lock()
                let updates = self.pendingHostCursors.removeValue(forKey: id)
                self.cursorLock.unlock()
                guard self.control === channel, channel.readyState == .open, self.helloAcknowledged,
                      let updates else { return }
                if let image = updates.image { self.onHostCursorImage?(image) }
                switch updates.location {
                case .legacy(let cursor):
                    self.onHostCursor?(cursor)
                    self.updateCursorWatchdog(visible: cursor.shape != 0)
                case .native(let position):
                    self.onHostCursorPosition?(position)
                    self.updateCursorWatchdog(visible: position.imageID != 0)
                case nil: break
                }
            }
        }
        return true
    }

    func dataChannel(_ dataChannel: RTCDataChannel, didReceiveMessageWith buffer: RTCDataBuffer) {
        guard buffer.isBinary else { return }
        let data = buffer.data
        if queueCursorUpdate(data, on: dataChannel) { return }
        DispatchQueue.main.async { [weak self] in
            guard let self, self.control === dataChannel else { return }
            self.receive(buffer.data)
        }
    }
}

private extension Data {
    var hex: String { map { String(format: "%02x", $0) }.joined() }
}
