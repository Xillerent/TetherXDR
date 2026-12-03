import Foundation
import Network
import UIKit

final class WiredStreamServer {
    private let queue = DispatchQueue(label: "com.tetherxdr.network", qos: .userInteractive)
    private var listener: NWListener?
    private var listenPort: UInt16?
    private var retryListen: DispatchWorkItem?
    private var activeConnection: NWConnection?
    private let videoReceiveBudget = VideoReceiveBudget(capacity: 4)
    private var activeGeneration: UInt64 = 0
    private var receivePending = false
    private var backgrounded = false
    private var sendSeq: UInt64 = 1

    // Clock offset estimate: client_us - host_us
    private var clockOffsetUs: Int64 = 0
    private var hasClockSync: Bool = false

    var onConnectionStateChanged: ((Bool, String) -> Void)?
    var onSetupFailure: ((UInt32, UInt32) -> Void)?
    var onHelloAck: ((TxdrHelloAck) -> Void)?
    var onLinkDiagnostics: ((TxdrLinkDiagnostics) -> Void)?
    var onVideoPacket: ((TxdrVideoFrameMeta, Data, UInt32, @escaping () -> Void) -> Void)?
    var onAudioPacket: ((TxdrAudioMeta, Data) -> Void)?
    var onDisplayState: ((TxdrDisplayPowerState) -> Void)?

    func startListening(port: UInt16 = TxdrProtocol.defaultTcpPort) {
        let serviceName = UIDevice.current.name
        queue.async { [weak self] in
            guard let self else { return }
            self.backgrounded = false
            self.listenPort = port
            guard self.listener == nil else { return }
            self.createListener(port: port, serviceName: serviceName)
        }
    }

    private func retryListener(port: UInt16, serviceName: String) {
        retryListen?.cancel()
        let retry = DispatchWorkItem { [weak self] in
            guard let self, self.listenPort == port, self.listener == nil else { return }
            self.createListener(port: port, serviceName: serviceName)
        }
        retryListen = retry
        queue.asyncAfter(deadline: .now() + 1, execute: retry)
    }

    private func createListener(port: UInt16, serviceName: String) {
        let tcpOptions = NWProtocolTCP.Options()
        tcpOptions.noDelay = true
        tcpOptions.enableFastOpen = true
        tcpOptions.connectionTimeout = 5

        let params = NWParameters(tls: nil, tcp: tcpOptions)
        params.allowLocalEndpointReuse = true
        params.serviceClass = .interactiveVideo

        guard let nwPort = NWEndpoint.Port(rawValue: port),
              let newListener = try? NWListener(using: params, on: nwPort) else {
            onConnectionStateChanged?(false, "Listener init failed · retrying")
            retryListener(port: port, serviceName: serviceName)
            return
        }

        // Advertise Bonjour so direct wired NIC auto-mode can discover iPad automatically too
        newListener.service = NWListener.Service(name: serviceName, type: "_tetherxdr._tcp")

        newListener.stateUpdateHandler = { [weak self, weak newListener] state in
            guard let self, let newListener, self.listener === newListener else { return }
            switch state {
            case .ready:
                if self.activeConnection == nil {
                    self.onConnectionStateChanged?(false, "Listening :\(port)")
                }
            case .failed(let err):
                newListener.cancel()
                self.listener = nil
                if self.activeConnection == nil {
                    self.onConnectionStateChanged?(false, "Listener failed · \(err.localizedDescription) · retrying")
                }
                self.retryListener(port: port, serviceName: serviceName)
            default:
                break
            }
        }

        newListener.newConnectionHandler = { [weak self, weak newListener] conn in
            guard let self, let newListener, self.listener === newListener else { conn.cancel(); return }
            self.acceptConnection(conn)
        }

        listener = newListener
        newListener.start(queue: queue)
    }

    /// Finishes the lifecycle message within UIKit's short transition window.
    func suspend(completion: @escaping () -> Void) {
        queue.async { [weak self] in
            guard let self else { completion(); return }
            self.backgrounded = true
            self.listenPort = nil
            self.retryListen?.cancel()
            self.retryListen = nil
            self.listener?.cancel()
            self.listener = nil
            guard let conn = self.activeConnection, conn.state == .ready else {
                self.activeConnection?.cancel()
                completion()
                return
            }
            let header = TxdrPacketHeader(type: .clientBackground, payloadSize: 0,
                                          seqId: self.sendSeq,
                                          timestampUs: MonotonicClock.nowMicros())
            self.sendSeq &+= 1
            conn.send(content: header.encode(), contentContext: .finalMessage, isComplete: true,
                      completion: .contentProcessed { _ in completion() })
        }
    }

    func stop() {
        queue.sync {
            listenPort = nil
            retryListen?.cancel()
            retryListen = nil
            videoReceiveBudget.endConnection(activeGeneration)
            activeConnection?.cancel()
            activeConnection = nil
            receivePending = false
            listener?.cancel()
            listener = nil
        }
    }

    private func acceptConnection(_ conn: NWConnection) {
        activeConnection?.cancel()
        activeConnection = conn
        receivePending = false
        let generation = videoReceiveBudget.beginConnection()
        activeGeneration = generation
        hasClockSync = false

        conn.stateUpdateHandler = { [weak self] state in
            guard let self, self.activeConnection === conn, self.activeGeneration == generation else { return }
            switch state {
            case .ready:
                self.onConnectionStateChanged?(false, "Windows · preparing display")
                self.sendHelloReq()
                self.receiveHeader(on: conn, generation: generation)
            case .failed(let err):
                if self.activeConnection === conn {
                    self.activeConnection = nil
                    self.onConnectionStateChanged?(false, "Disconnected: \(err.localizedDescription)")
                }
            case .cancelled:
                if self.activeConnection === conn {
                    self.activeConnection = nil
                    self.onConnectionStateChanged?(false, "Waiting for USB / Wired Host")
                }
            default:
                break
            }
        }
        conn.start(queue: queue)
    }

    private func sendHelloReq() {
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            let screen = UIScreen.main
            let native = screen.nativeBounds
            let w = UInt16(max(native.width, native.height))
            let h = UInt16(min(native.width, native.height))
            let maxHz = UInt16(screen.maximumFramesPerSecond)
            let scale = UInt16((screen.nativeScale * 100.0).rounded())
            let edr = UInt32((screen.potentialEDRHeadroom * 100.0).rounded())
            let caps: UInt32 = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 4) | (1 << 5)

            let req = TxdrHelloReq(
                nativeWidth: w,
                nativeHeight: h,
                maxRefreshHz: maxHz,
                scaleX100: scale,
                capabilityFlags: caps,
                edrHeadroomX100: edr,
                deviceName: UIDevice.current.name
            )
            self.sendPacket(type: .helloReq, payload: req.encode())
        }
    }

    func sendKeyframeRequest() {
        sendPacket(type: .keyframeReq, payload: Data())
    }

    func sendInputReset() {
        sendPacket(type: .inputReset, payload: Data())
    }

    func sendPenEvent(_ ev: TxdrPenEvent) {
        sendPacket(type: .inputPen, payload: ev.encode())
    }

    func sendTouchBatch(_ points: [TxdrTouchPoint], palmRejected: Bool) {
        var payload = Data(capacity: 4 + points.count * TxdrProtocol.touchPointSize)
        payload.append(UInt8(min(points.count, 10)))
        payload.append(palmRejected ? 1 : 0)
        payload.appendLE(UInt16(0))
        for pt in points.prefix(10) {
            pt.encode(into: &payload)
        }
        sendPacket(type: .inputTouch, payload: payload)
    }

    func sendClientStats(_ stats: TxdrClientStats) {
        sendPacket(type: .clientStats, payload: stats.encode())
    }

    private func sendPacket(type: TxdrPacketType, payload: Data) {
        queue.async { [weak self] in
            guard let self, !self.backgrounded, let conn = self.activeConnection, conn.state == .ready else { return }
            let seq = self.sendSeq
            self.sendSeq &+= 1
            let header = TxdrPacketHeader(
                type: type,
                payloadSize: UInt32(payload.count),
                seqId: seq,
                timestampUs: MonotonicClock.nowMicros()
            )
            var packet = header.encode()
            if !payload.isEmpty { packet.append(payload) }
            conn.send(content: packet, completion: .contentProcessed { _ in })
        }
    }

    private func receiveHeader(on conn: NWConnection, generation: UInt64) {
        guard activeConnection === conn, activeGeneration == generation,
              !receivePending, videoReceiveBudget.canReceive(generation) else { return }
        receivePending = true
        conn.receive(minimumIncompleteLength: TxdrProtocol.headerSize, maximumLength: TxdrProtocol.headerSize) { [weak self] content, _, isComplete, error in
            guard let self else { return }
            guard self.activeConnection === conn, self.activeGeneration == generation else { return }
            self.receivePending = false
            if error != nil || isComplete {
                conn.cancel()
                return
            }
            guard let data = content, let header = TxdrPacketHeader(data: data) else {
                conn.cancel()
                return
            }
            let payloadLen = Int(header.payloadSize)
            if payloadLen == 0 {
                self.handlePacket(header: header, payload: Data(), generation: generation)
                self.receiveHeader(on: conn, generation: generation)
            } else if payloadLen <= 32 * 1024 * 1024 {
                self.receivePayload(on: conn, header: header, length: payloadLen, generation: generation)
            } else {
                conn.cancel()
            }
        }
    }

    private func receivePayload(on conn: NWConnection, header: TxdrPacketHeader, length: Int, generation: UInt64) {
        guard activeConnection === conn, activeGeneration == generation, !receivePending else { return }
        receivePending = true
        conn.receive(minimumIncompleteLength: length, maximumLength: length) { [weak self] content, _, isComplete, error in
            guard let self else { return }
            guard self.activeConnection === conn, self.activeGeneration == generation else { return }
            self.receivePending = false
            if error != nil || isComplete {
                conn.cancel()
                return
            }
            if let payload = content {
                let ticket = self.handlePacket(header: header, payload: payload, generation: generation)
                if ticket != nil && !self.videoReceiveBudget.canReceive(generation) { return }
            }
            self.receiveHeader(on: conn, generation: generation)
        }
    }

    private func handlePacket(header: TxdrPacketHeader, payload: Data, generation: UInt64) -> VideoReceiveBudget.Ticket? {
        guard let type = TxdrPacketType(rawValue: header.type) else { return nil }
        let recvUs = MonotonicClock.nowMicros()

        switch type {
        case .linkDiagnostics:
            if let diagnostics = TxdrLinkDiagnostics(data: payload) {
                onLinkDiagnostics?(diagnostics)
            }

        case .setupStatus:
            if payload.count == 8 {
                onSetupFailure?(payload.readLE(UInt32.self, at: 0), payload.readLE(UInt32.self, at: 4))
            }

        case .helloAck:
            if let ack = TxdrHelloAck(data: payload) {
                clockOffsetUs = Int64(recvUs) - Int64(ack.hostTimeUs)
                hasClockSync = true
                onConnectionStateChanged?(true, "Connected")
                onHelloAck?(ack)
            }

        case .ping:
            guard payload.count >= TxdrProtocol.pingPongSize else { return nil }
            let hostSendUs = payload.readLE(UInt64.self, at: 0)
            // Update smoothed clock offset
            let rawOffset = Int64(recvUs) - Int64(hostSendUs)
            if hasClockSync {
                clockOffsetUs = (clockOffsetUs * 7 + rawOffset) / 8
            } else {
                clockOffsetUs = rawOffset
                hasClockSync = true
            }
            var reply = Data(capacity: TxdrProtocol.pingPongSize)
            reply.appendLE(hostSendUs)
            reply.appendLE(recvUs)
            reply.appendLE(MonotonicClock.nowMicros())
            sendPacket(type: .pong, payload: reply)

        case .videoFrame:
            guard !backgrounded, payload.count > TxdrProtocol.videoMetaSize,
                  let meta = TxdrVideoFrameMeta(data: payload),
                  let ticket = videoReceiveBudget.reserve(generation) else { return nil }
            let nalData = payload.subdata(in: TxdrProtocol.videoMetaSize..<payload.count)
            var transferUs: UInt32 = 0
            if hasClockSync {
                let estimatedHostNow = Int64(recvUs) - clockOffsetUs
                let diff = estimatedHostNow - Int64(meta.sendQpcUs)
                if diff > 0 && diff < 200_000 {
                    transferUs = UInt32(diff)
                }
            }
            guard let onVideoPacket else {
                _ = videoReceiveBudget.release(ticket)
                return nil
            }
            onVideoPacket(meta, nalData, transferUs) { [weak self] in
                guard let self else { return }
                self.queue.async {
                    guard self.activeGeneration == generation,
                          self.videoReceiveBudget.release(ticket),
                          let conn = self.activeConnection else { return }
                    self.receiveHeader(on: conn, generation: generation)
                }
            }
            return ticket

        case .audioPacket:
            guard !backgrounded, payload.count > TxdrProtocol.audioMetaSize,
                  let meta = TxdrAudioMeta(data: payload) else { return nil }
            let audioBytes = payload.subdata(in: TxdrProtocol.audioMetaSize..<payload.count)
            onAudioPacket?(meta, audioBytes)

        case .displayState:
            if payload.count >= 1, let state = TxdrDisplayPowerState(rawValue: payload[payload.startIndex]) {
                onDisplayState?(state)
            }

        default:
            break
        }
        return nil
    }
}
