import Foundation
import Network
import UIKit

final class WiredStreamServer {
    enum DisconnectResult {
        case removed, removalFailed, unconfirmed
    }

    private let queue = DispatchQueue(label: "com.tetherxdr.network", qos: .userInteractive)
    private let sessionTraffic = StreamTrafficCounter()
    var sessionTrafficBytes: UInt64 { sessionTraffic.total }
    private var listener: NWListener?
    private var rendezvousListener: NWListener?
    private var rendezvousRetry: DispatchWorkItem?
    private var rendezvousConnections: [ObjectIdentifier: NWConnection] = [:]
    private var listenPort: UInt16?
    private var listenCandidates: [UInt16] = []
    private var wiredPortSettings = WiredPortSettings()
    private var retryListen: DispatchWorkItem?
    private var activeConnection: NWConnection?
    private var wirelessDestination: WirelessDestination?
    private var wirelessProfile = WirelessStreamProfile()
    private var nativeSize: (width: UInt16, height: UInt16)?
    private var wirelessCrypto: WirelessCrypto?
    private var wirelessRetry: DispatchWorkItem?
    private var wirelessDeadline: DispatchWorkItem?
    private var lastPeerPacketUs: UInt64 = 0
    private var lastVideoRecoveryRequestUs: UInt64 = 0
    private var recoverExtendedOnHandshake = false
    private var canSendPackets = false
    private let videoReceiveBudget = VideoReceiveBudget(capacity: 4)
    private var activeGeneration: UInt64 = 0
    private var receivePending = false
    private var backgrounded = false
    private var sendSeq: UInt64 = 1
    private var pendingDisconnect: ((DisconnectResult) -> Void)?
    private var disconnectTimeout: DispatchWorkItem?
    private var wantsPCMAudio = PCMAudioPreference.load()
    private var wiredBitrateOverride = 0
    private var hostSupportsWiredBitrate = false
    private var hostSupportsPCMAudioPreference = false
    private var hostAllowsPCMAudio = false
    private var hostSupportsManualDisconnect: Bool?
    private var hostSupportsVirtualKeyboard = false
    private var hostSupportsDisplayTargets = false
    private var hostSupportsInputText = false
    private var knownDisplayStatus: TxdrDisplayTargetStatus?
    private var pendingText: (sequence: UInt64, completion: (Bool) -> Void)?
    private var textTimeout: DispatchWorkItem?
    private var heldKeyboardUsages: [UInt8] = []
    private var keyboardHeartbeat: DispatchSourceTimer?
    private var usbPairingCallback: ((WirelessPairingDetails?) -> Void)?
    private var usbPairingTimeout: DispatchWorkItem?
    private var isUsbSession = false

    // Clock offset estimate: client_us - host_us
    private var clockOffsetUs: Int64 = 0
    private var hasClockSync: Bool = false

    var onConnectionStateChanged: ((Bool, String) -> Void)?
    var onSetupFailure: ((UInt32, UInt32) -> Void)?
    var onHelloAck: ((TxdrHelloAck) -> Void)?
    var onMouseRecenterStatus: ((UInt8) -> Void)?
    var onLinkDiagnostics: ((TxdrLinkDiagnostics) -> Void)?
    var onVideoPacket: ((TxdrVideoFrameMeta, Data, UInt32, @escaping () -> Void) -> Void)?
    var onAudioPacket: ((TxdrAudioMeta, Data) -> Void)?
    var onAudioStopped: (() -> Void)?
    var onDisplayState: ((TxdrDisplayPowerState) -> Void)?
    var onDesktopCaptureState: ((TxdrDesktopCaptureState) -> Void)?
    var onDisplayTargets: (([TxdrDisplayTarget]) -> Void)?
    var onDisplayTargetStatus: ((TxdrDisplayTargetStatus) -> Void)?
    var onVideoSourceChanged: (() -> Void)?

    func setWiredBitrate(_ mbps: Int) {
        guard let payload = TxdrWiredBitrate.encode(mbps) else { return }
        queue.async { [weak self] in
            guard let self else { return }
            self.wiredBitrateOverride = mbps
            if let conn = self.activeConnection, self.hostSupportsWiredBitrate,
               self.canSendPackets, !self.backgrounded, self.pendingDisconnect == nil {
                self.sendWirePacket(type: .wiredBitrate, payload: payload, on: conn)
            }
        }
    }

    func setPCMAudioRequested(_ enabled: Bool) {
        queue.async { [weak self] in
            guard let self else { return }
            self.wantsPCMAudio = enabled
            if !enabled { self.onAudioStopped?() }
            if let conn = self.activeConnection, self.hostSupportsPCMAudioPreference, self.canSendPackets,
               !self.backgrounded, self.pendingDisconnect == nil {
                self.sendWirePacket(type: .audioPreference, payload: PCMAudioPreference.encode(enabled), on: conn)
            }
        }
    }

    func startListening(settings: WiredPortSettings = .load(), rebind: Bool = false,
                        recoveringExtendedDisplay: Bool = false) {
        queue.async { [weak self] in
            guard let self, self.pendingDisconnect == nil else { return }
            self.prepareConnection(recoveringExtendedDisplay: recoveringExtendedDisplay)
            self.wiredPortSettings = settings
            if self.wirelessDestination != nil || self.wirelessCrypto != nil {
                if let conn = self.activeConnection, self.canSendPackets, self.wirelessCrypto != nil {
                    self.sendWirePacket(type: .clientBackground, payload: Data(), on: conn, final: true) { _ in conn.cancel() }
                    self.queue.asyncAfter(deadline: .now() + 0.25) { conn.cancel() }
                    self.activeConnection = nil
                }
                self.stopWirelessAttempts()
                self.closeActiveConnection()
            }
            if rebind {
                self.closeListener()
                self.closeActiveConnection()
            } else if recoveringExtendedDisplay && self.activeConnection == nil {
                self.closeListener()
            }
            let candidates = settings.candidates
            guard !candidates.isEmpty else { return }
            if self.listener != nil && self.listenCandidates != candidates && self.activeConnection == nil {
                self.closeListener()
            }
            self.listenCandidates = candidates
            self.listenPort = self.listenPort.flatMap { candidates.contains($0) ? $0 : nil } ?? candidates[0]
            guard self.listener == nil else { return }
            self.retryListen?.cancel()
            self.retryListen = nil
            if let port = self.listenPort { self.createListener(port: port) }
        }
    }

    func startWireless(_ destination: WirelessDestination, profile: WirelessStreamProfile,
                       recoveringExtendedDisplay: Bool = false) {
        queue.async { [weak self] in
            guard let self, self.pendingDisconnect == nil else { return }
            self.prepareConnection(recoveringExtendedDisplay: recoveringExtendedDisplay)
            self.closeListener()
            self.wirelessProfile = profile
            if self.wirelessDestination == destination, self.activeConnection != nil { return }
            self.stopWirelessAttempts()
            self.closeActiveConnection()
            self.wirelessDestination = destination
            self.dialWireless(destination)
        }
    }

    private func prepareConnection(recoveringExtendedDisplay: Bool) {
        let discardPreviousConnection = backgrounded || recoveringExtendedDisplay
        backgrounded = false
        if recoveringExtendedDisplay { recoverExtendedOnHandshake = true }
        if discardPreviousConnection { closeActiveConnection() }
    }

    func updateWirelessProfile(_ profile: WirelessStreamProfile) {
        queue.async { [weak self] in
            guard let self else { return }
            self.wirelessProfile = profile
            if self.wirelessDestination != nil, self.canSendPackets, self.pendingDisconnect == nil,
               let conn = self.activeConnection, let size = self.nativeSize {
                self.sendWirePacket(type: .wirelessProfile,
                                    payload: profile.encode(nativeWidth: size.width, nativeHeight: size.height), on: conn)
            }
        }
    }

    func requestUsbPairing(_ completion: @escaping (WirelessPairingDetails?) -> Void) {
        queue.async { [weak self] in
            guard let self, self.isUsbSession, self.canSendPackets, let conn = self.activeConnection else {
                DispatchQueue.main.async { completion(nil) }
                return
            }
            self.finishUsbPairing(nil)
            self.usbPairingCallback = completion
            let deadline = DispatchWorkItem { [weak self] in self?.finishUsbPairing(nil) }
            self.usbPairingTimeout = deadline
            self.queue.asyncAfter(deadline: .now() + 3, execute: deadline)
            self.sendWirePacket(type: .wirelessPairingReq, payload: Data(), on: conn)
        }
    }

    private func finishUsbPairing(_ details: WirelessPairingDetails?) {
        usbPairingTimeout?.cancel()
        usbPairingTimeout = nil
        if let callback = usbPairingCallback { DispatchQueue.main.async { callback(details) } }
        usbPairingCallback = nil
    }

    private func dialWireless(_ destination: WirelessDestination) {
        guard !backgrounded, activeConnection == nil, wirelessDestination == destination,
              let port = NWEndpoint.Port(rawValue: destination.port),
              let crypto = WirelessCrypto(pairingKey: destination.key) else { return }
        let options = NWProtocolTCP.Options()
        options.noDelay = true
        options.connectionTimeout = 5
        let parameters = NWParameters(tls: nil, tcp: options)
        parameters.serviceClass = .interactiveVideo
        let conn = NWConnection(host: NWEndpoint.Host(destination.host), port: port, using: parameters)
        onConnectionStateChanged?(false, "Connecting to Windows…")
        let deadline = DispatchWorkItem { [weak self, weak conn] in
            guard let self, let conn, self.activeConnection === conn, !self.canSendPackets else { return }
            conn.cancel()
        }
        wirelessDeadline = deadline
        queue.asyncAfter(deadline: .now() + (destination.viaRelay ? 12 : 6), execute: deadline)
        acceptConnection(conn, crypto: crypto, viaRelay: destination.viaRelay)
    }

    private func stopWirelessAttempts() {
        wirelessDestination = nil
        wirelessRetry?.cancel()
        wirelessRetry = nil
        wirelessDeadline?.cancel()
        wirelessDeadline = nil
    }

    private func closeActiveConnection() {
        hostSupportsPCMAudioPreference = false
        hostSupportsWiredBitrate = false
        hostAllowsPCMAudio = false
        onAudioStopped?()
        clearKeyboardState()
        hostSupportsVirtualKeyboard = false
        hostSupportsDisplayTargets = false
        hostSupportsInputText = false
        knownDisplayStatus = nil
        finishText(false)
        finishUsbPairing(nil)
        isUsbSession = false
        videoReceiveBudget.endConnection(activeGeneration)
        canSendPackets = false
        nativeSize = nil
        wirelessCrypto = nil
        receivePending = false
        let conn = activeConnection
        activeConnection = nil
        conn?.cancel()
    }

    private func retryListener(port: UInt16) {
        retryListen?.cancel()
        let retry = DispatchWorkItem { [weak self] in
            guard let self, !self.backgrounded, self.listenPort == port, self.listener == nil else { return }
            if self.listenCandidates.count > 1,
               let current = self.listenCandidates.firstIndex(of: port) {
                let next = self.listenCandidates[(current + 1) % self.listenCandidates.count]
                self.listenPort = next
            }
            if let next = self.listenPort { self.createListener(port: next) }
        }
        retryListen = retry
        queue.asyncAfter(deadline: .now() + 1, execute: retry)
    }

    private func createListener(port: UInt16) {
        let tcpOptions = NWProtocolTCP.Options()
        tcpOptions.noDelay = true
        tcpOptions.connectionTimeout = 5

        let params = NWParameters(tls: nil, tcp: tcpOptions)
        params.allowLocalEndpointReuse = true
        params.serviceClass = .interactiveVideo

        guard let nwPort = NWEndpoint.Port(rawValue: port),
              let newListener = try? NWListener(using: params, on: nwPort) else {
            onConnectionStateChanged?(false, "Listener init failed · retrying")
            retryListener(port: port)
            return
        }

        newListener.stateUpdateHandler = { [weak self, weak newListener] state in
            guard let self, let newListener, self.listener === newListener else { return }
            switch state {
            case .ready:
                if self.activeConnection == nil {
                    self.onConnectionStateChanged?(false, "Listening :\(port)")
                }
                if self.wiredPortSettings.automatic { self.startRendezvousListener() }
            case .failed(let err), .waiting(let err):
                newListener.cancel()
                self.listener = nil
                self.stopRendezvousListener()
                if self.activeConnection == nil {
                    self.onConnectionStateChanged?(false, "Listener failed · \(err.localizedDescription) · retrying")
                }
                self.retryListener(port: port)
            case .cancelled:
                self.listener = nil
                self.retryListener(port: port)
            default:
                break
            }
        }

        newListener.newConnectionHandler = { [weak self, weak newListener] conn in
            guard let self, let newListener, self.listener === newListener,
                  self.activeConnection == nil else { conn.cancel(); return }
            self.acceptConnection(conn)
        }

        listener = newListener
        newListener.start(queue: queue)
    }

    private func startRendezvousListener() {
        guard wiredPortSettings.automatic, let servicePort = listenPort, rendezvousListener == nil,
              let port = NWEndpoint.Port(rawValue: TxdrProtocol.wiredPortRendezvousPort) else { return }
        let newListener: NWListener
        do {
            newListener = try NWListener(using: NWParameters(tls: nil, tcp: NWProtocolTCP.Options()), on: port)
        } catch {
            onConnectionStateChanged?(false, "Listening :\(servicePort) · Auto matching unavailable")
            retryRendezvousListener()
            return
        }
        newListener.stateUpdateHandler = { [weak self, weak newListener] state in
            guard let self, let newListener, self.rendezvousListener === newListener else { return }
            switch state {
            case .ready:
                if let servicePort = self.listenPort {
                    self.onConnectionStateChanged?(false, "Listening :\(servicePort)")
                }
            case .failed, .waiting:
                newListener.cancel()
                self.rendezvousListener = nil
                if let servicePort = self.listenPort {
                    self.onConnectionStateChanged?(false, "Listening :\(servicePort) · Auto matching unavailable")
                }
                self.retryRendezvousListener()
            case .cancelled:
                self.rendezvousListener = nil
            default:
                break
            }
        }
        newListener.newConnectionHandler = { [weak self, weak newListener] connection in
            guard let self, let newListener, self.rendezvousListener === newListener else {
                connection.cancel()
                return
            }
            self.handleRendezvousConnection(connection)
        }
        rendezvousListener = newListener
        newListener.start(queue: queue)
    }

    private func retryRendezvousListener() {
        guard wiredPortSettings.automatic, listenPort != nil else { return }
        rendezvousRetry?.cancel()
        let retry = DispatchWorkItem { [weak self] in self?.startRendezvousListener() }
        rendezvousRetry = retry
        queue.asyncAfter(deadline: .now() + 2, execute: retry)
    }

    private func handleRendezvousConnection(_ connection: NWConnection) {
        guard wiredPortSettings.automatic, listenPort != nil, rendezvousConnections.count < 4 else {
            connection.cancel()
            return
        }
        let id = ObjectIdentifier(connection)
        rendezvousConnections[id] = connection
        connection.stateUpdateHandler = { [weak self, weak connection] state in
            guard let self, let connection else { return }
            if case .failed = state { self.finishRendezvousConnection(connection) }
            if case .cancelled = state { self.rendezvousConnections.removeValue(forKey: id) }
        }
        connection.start(queue: queue)
        connection.receive(minimumIncompleteLength: TxdrProtocol.wiredPortRendezvousQuery.count,
                           maximumLength: TxdrProtocol.wiredPortRendezvousQuery.count) { [weak self, weak connection] data, _, _, error in
            guard let self, let connection, error == nil,
                  data == TxdrProtocol.wiredPortRendezvousQuery,
                  let port = self.listenPort else {
                if let self, let connection { self.finishRendezvousConnection(connection) }
                return
            }
            let value = port.bigEndian
            var response = Data([0x54, 0x58, 0x44, 0x50, 0x01, 0x00]) // TXDP v1, reserved
            withUnsafeBytes(of: value) { response.append(contentsOf: $0) }
            connection.send(content: response, contentContext: .defaultMessage, isComplete: true,
                            completion: .contentProcessed { [weak self, weak connection] _ in
                guard let self, let connection else { return }
                self.finishRendezvousConnection(connection)
            })
        }
        queue.asyncAfter(deadline: .now() + 1.25) { [weak self, weak connection] in
            guard let self, let connection, self.rendezvousConnections[id] != nil else { return }
            self.finishRendezvousConnection(connection)
        }
    }

    private func finishRendezvousConnection(_ connection: NWConnection) {
        rendezvousConnections.removeValue(forKey: ObjectIdentifier(connection))
        connection.stateUpdateHandler = nil
        connection.cancel()
    }

    private func stopRendezvousListener() {
        rendezvousRetry?.cancel()
        rendezvousRetry = nil
        rendezvousListener?.cancel()
        rendezvousListener = nil
        let connections = Array(rendezvousConnections.values)
        rendezvousConnections.removeAll()
        connections.forEach { $0.cancel() }
    }

    /// Finishes the lifecycle message within UIKit's short transition window.
    func suspend(completion: @escaping () -> Void) {
        queue.async { [weak self] in
            guard let self else { completion(); return }
            self.backgrounded = true
            self.clearKeyboardState()
            self.closeListener()
            self.stopWirelessAttempts()
            guard let conn = self.activeConnection, self.canSendPackets else {
                self.activeConnection?.cancel()
                completion()
                return
            }
            self.sendWirePacket(type: .clientBackground, payload: Data(), on: conn, final: true) { _ in completion() }
        }
    }

    func stop() {
        queue.sync {
            closeListener()
            stopWirelessAttempts()
            disconnectTimeout?.cancel()
            pendingDisconnect = nil
            recoverExtendedOnHandshake = false
            closeActiveConnection()
            sessionTraffic.reset()
        }
    }

    private func closeListener() {
        listenPort = nil
        listenCandidates = []
        stopRendezvousListener()
        retryListen?.cancel()
        retryListen = nil
        listener?.cancel()
        listener = nil
    }

    func disconnectDisplay(completion: @escaping (DisconnectResult) -> Void) {
        queue.async { [weak self] in
            guard let self else { completion(.unconfirmed); return }
            self.closeListener()
            self.stopWirelessAttempts()
            self.pendingDisconnect = completion
            guard let conn = self.activeConnection, self.canSendPackets,
                  self.hostSupportsManualDisconnect != false else {
                self.finishDisconnect(.unconfirmed)
                return
            }
            let deadline = DispatchWorkItem { [weak self] in self?.finishDisconnect(.unconfirmed) }
            self.disconnectTimeout = deadline
            self.queue.asyncAfter(deadline: .now() + 8, execute: deadline)
            self.sendWirePacket(type: .hostDisconnectReq, payload: Data(), on: conn) { [weak self] sent in
                guard let self, self.activeConnection === conn, !sent else { return }
                self.finishDisconnect(.unconfirmed)
            }
            self.receiveHeader(on: conn, generation: self.activeGeneration)
        }
    }

    private func finishDisconnect(_ result: DisconnectResult) {
        guard let completion = pendingDisconnect else { return }
        pendingDisconnect = nil
        disconnectTimeout?.cancel()
        disconnectTimeout = nil
        recoverExtendedOnHandshake = false
        closeActiveConnection()
        sessionTraffic.reset()
        completion(result)
    }

    private func acceptConnection(_ conn: NWConnection, crypto: WirelessCrypto? = nil, viaRelay: Bool = false) {
        closeActiveConnection()
        activeConnection = conn
        wirelessCrypto = crypto
        receivePending = false
        let generation = videoReceiveBudget.beginConnection()
        activeGeneration = generation
        hasClockSync = false
        hostSupportsManualDisconnect = nil
        lastPeerPacketUs = MonotonicClock.nowMicros()
        watchConnectionTraffic(on: conn, generation: generation)

        conn.stateUpdateHandler = { [weak self, weak conn] state in
            guard let self, let conn, self.activeConnection === conn, self.activeGeneration == generation else { return }
            switch state {
            case .ready:
                if let crypto {
                    crypto.authenticate(on: conn, viaRelay: viaRelay) { [weak self] authenticated in
                        guard let self, self.activeConnection === conn else { return }
                        guard authenticated else { conn.cancel(); return }
                        self.wirelessDeadline?.cancel()
                        self.wirelessDeadline = nil
                        self.beginProtocol(on: conn, generation: generation)
                    }
                } else {
                    self.beginProtocol(on: conn, generation: generation)
                }
            case .failed(let err):
                self.connectionEnded("Disconnected: \(err.localizedDescription)")
            case .cancelled:
                self.connectionEnded("Waiting for USB / Wired Host")
            default:
                break
            }
        }
        conn.start(queue: queue)
    }

    private func connectionEnded(_ message: String) {
        if pendingDisconnect != nil {
            finishDisconnect(.unconfirmed)
            return
        }
        wirelessDeadline?.cancel()
        wirelessDeadline = nil
        closeActiveConnection()
        if let destination = wirelessDestination, !backgrounded {
            onConnectionStateChanged?(false, "Wireless disconnected · retrying")
            let retry = DispatchWorkItem { [weak self] in self?.dialWireless(destination) }
            wirelessRetry?.cancel()
            wirelessRetry = retry
            queue.asyncAfter(deadline: .now() + 1, execute: retry)
        } else {
            onConnectionStateChanged?(false, message)
        }
    }

    private func beginProtocol(on conn: NWConnection, generation: UInt64) {
        guard !backgrounded, !canSendPackets else { return }
        canSendPackets = true
        onConnectionStateChanged?(false, "Windows · preparing display")
        sendHelloReq(on: conn, generation: generation)
        receiveHeader(on: conn, generation: generation)
    }

    private func watchConnectionTraffic(on conn: NWConnection, generation: UInt64) {
        queue.asyncAfter(deadline: .now() + 4) { [weak self, weak conn] in
            guard let self, let conn, self.activeConnection === conn,
                  self.activeGeneration == generation, !self.backgrounded, self.pendingDisconnect == nil else { return }
            if MonotonicClock.nowMicros() - self.lastPeerPacketUs >= 8_000_000 {
                self.connectionEnded("Windows did not respond · reconnecting")
            } else {
                self.watchConnectionTraffic(on: conn, generation: generation)
            }
        }
    }

    private func sendHelloReq(on conn: NWConnection, generation: UInt64) {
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
            let payload = req.encode()
            self.queue.async { [weak self] in
                guard let self, self.activeConnection === conn, self.activeGeneration == generation,
                      self.canSendPackets, !self.backgrounded, self.pendingDisconnect == nil else { return }
                self.nativeSize = (w, h)
                if self.wirelessCrypto != nil {
                    self.sendWirePacket(type: .wirelessProfile,
                                        payload: self.wirelessProfile.encode(nativeWidth: w, nativeHeight: h), on: conn)
                }
                self.sendWirePacket(type: .helloReq, payload: payload, on: conn)
                if self.recoverExtendedOnHandshake {
                    let recovery = TxdrDisplaySelection().encode(requestID: TxdrDisplaySelection.recoveryRequestID)
                    self.sendWirePacket(type: .selectDisplayTarget, payload: recovery, on: conn)
                }
            }
        }
    }

    func sendKeyframeRequest() {
        sendPacket(type: .keyframeReq, payload: Data())
    }

    func sendInputReset() {
        queue.async { [weak self] in self?.clearKeyboardState() }
        sendPacket(type: .inputReset, payload: Data())
    }

    func requestDisplayTargets() {
        sendPacket(type: .displayTargetsRequest, payload: Data())
    }

    func selectDisplayTarget(_ selection: TxdrDisplaySelection, requestID: UInt32) {
        sendPacket(type: .selectDisplayTarget, payload: selection.encode(requestID: requestID))
    }

    func sendText(_ text: String, completion: @escaping (Bool) -> Void) {
        let payload = Data(text.utf8)
        guard !payload.isEmpty, payload.count <= TxdrProtocol.maxInputTextBytes, !payload.contains(0) else {
            completion(false)
            return
        }
        queue.async { [weak self] in
            guard let self, self.hostSupportsInputText, !self.backgrounded, self.pendingDisconnect == nil,
                  self.canSendPackets, let conn = self.activeConnection, self.pendingText == nil else {
                completion(false)
                return
            }
            let sequence = self.sendSeq
            self.pendingText = (sequence, completion)
            let timeout = DispatchWorkItem { [weak self] in
                guard let self, self.pendingText?.sequence == sequence else { return }
                self.finishText(false)
            }
            self.textTimeout = timeout
            self.queue.asyncAfter(deadline: .now() + 4, execute: timeout)
            self.sendWirePacket(type: .inputText, payload: payload, on: conn)
        }
    }

    private func finishText(_ accepted: Bool) {
        textTimeout?.cancel()
        textTimeout = nil
        let completion = pendingText?.completion
        pendingText = nil
        completion?(accepted)
    }

    func sendKeyboardState(_ usages: [UInt8]) {
        guard usages.count <= TxdrProtocol.virtualKeyboardKeyCount else { return }
        queue.async { [weak self] in
            guard let self, self.hostSupportsVirtualKeyboard, !self.backgrounded,
                  self.pendingDisconnect == nil, self.canSendPackets, let conn = self.activeConnection,
                  usages != self.heldKeyboardUsages else { return }

            self.heldKeyboardUsages = usages
            self.sendWirePacket(type: .inputKeyboard, payload: Data(usages), on: conn)
            if usages.isEmpty {
                self.clearKeyboardState()
            } else if self.keyboardHeartbeat == nil {
                self.startKeyboardHeartbeat(on: conn)
            }
        }
    }

    private func startKeyboardHeartbeat(on connection: NWConnection) {
        let timer = DispatchSource.makeTimerSource(queue: queue)
        timer.schedule(deadline: .now() + .milliseconds(500), repeating: .milliseconds(500))
        timer.setEventHandler { [weak self, weak connection] in
            guard let self, let connection, self.activeConnection === connection,
                  self.canSendPackets, !self.backgrounded, self.pendingDisconnect == nil,
                  !self.heldKeyboardUsages.isEmpty else { return }
            self.sendWirePacket(type: .inputKeyboard, payload: Data(self.heldKeyboardUsages), on: connection)
        }
        keyboardHeartbeat = timer
        timer.activate()
    }

    private func clearKeyboardState() {
        keyboardHeartbeat?.cancel()
        keyboardHeartbeat = nil
        heldKeyboardUsages.removeAll()
    }

    func sendPenEvent(_ ev: TxdrPenEvent) {
        sendPacket(type: .inputPen, payload: ev.encode())
    }

    func sendMouseEvent(_ event: TxdrMouseEvent) {
        sendPacket(type: .inputMouse, payload: event.encode())
    }

    func sendMouseRelative(_ movement: TxdrMouseDelta) {
        sendPacket(type: .inputMouseRelative, payload: movement.encode())
    }

    func sendMouseRecenter() { sendPacket(type: .inputMouseRecenter, payload: Data()) }

    func sendCursorPresentation(_ mode: UInt8) {
        sendPacket(type: .cursorPresentation, payload: Data([mode]))
    }

    func sendMouseMode(_ enabled: Bool) {
        sendPacket(type: .inputMouseMode, payload: TxdrMouseMode(enabled: enabled).encode())
    }

    func sendMouseWheel(_ delta: Int16) {
        sendPacket(type: .inputMouseWheel, payload: TxdrMouseWheel(delta: delta).encode())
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
            guard let self, !self.backgrounded, self.pendingDisconnect == nil,
                  self.canSendPackets, let conn = self.activeConnection else { return }
            self.sendWirePacket(type: type, payload: payload, on: conn)
        }
    }

    private func sendWirePacket(type: TxdrPacketType, payload: Data, on conn: NWConnection,
                                final: Bool = false, completion: ((Bool) -> Void)? = nil) {
        let header = TxdrPacketHeader(type: type, payloadSize: UInt32(payload.count), seqId: sendSeq,
                                      timestampUs: MonotonicClock.nowMicros())
        sendSeq &+= 1
        var packet = header.encode()
        packet.append(payload)
        if let wirelessCrypto {
            guard let encrypted = wirelessCrypto.seal(packet) else {
                completion?(false)
                conn.cancel()
                return
            }
            packet = encrypted
        }
        let byteCount = packet.count
        let generation = activeGeneration
        conn.send(content: packet, contentContext: final ? .finalMessage : .defaultMessage, isComplete: true,
                  completion: .contentProcessed { [weak self] error in
            if let self, error == nil, self.activeConnection === conn, self.activeGeneration == generation {
                self.sessionTraffic.record(byteCount)
            }
            completion?(error == nil)
            if error != nil { conn.cancel() }
        })
    }

    private func validIncomingHeader(_ header: TxdrPacketHeader) -> Bool {
        guard header.version == TxdrProtocol.version else { return false }
        let length = Int(header.payloadSize)
        switch TxdrPacketType(rawValue: header.type) {
        case .videoFrame:
            return length > TxdrProtocol.videoMetaSize && length <= 32 * 1024 * 1024
        case .audioPacket:
            return length > TxdrProtocol.audioMetaSize && length <= 1024 * 1024
        case .helloAck:
            return length >= TxdrProtocol.helloAckSize && length <= 4096
        case .ping, .pong, .setupStatus, .inputTextResult, .mouseRecenterStatus,
             .hostDisconnectAck, .displayState, .desktopCapturePaused, .audioPreference, .wiredBitrate:
            return length <= 4096
        default:
            // Preserve the existing bound for extensible and unknown packets.
            return length <= 32 * 1024 * 1024
        }
    }

    private func receiveHeader(on conn: NWConnection, generation: UInt64) {
        guard activeConnection === conn, activeGeneration == generation,
              !receivePending else { return }
        // A wired HEVC P-frame can reference every preceding frame. Pause the ordered
        // stream at a packet boundary until a decode completes instead of losing either
        // half of a dual-stream frame. Keep draining for the disconnect acknowledgement.
        guard wirelessCrypto != nil || pendingDisconnect != nil ||
              videoReceiveBudget.canReceive(generation) else { return }
        receivePending = true
        if let wirelessCrypto {
            wirelessCrypto.receive(on: conn) { [weak self] record, byteCount in
                guard let self, self.activeConnection === conn, self.activeGeneration == generation else { return }
                self.sessionTraffic.record(byteCount)
                self.receivePending = false
                guard let record, record.count >= TxdrProtocol.headerSize,
                      let header = TxdrPacketHeader(data: Data(record.prefix(TxdrProtocol.headerSize))),
                      self.validIncomingHeader(header),
                      Int(header.payloadSize) == record.count - TxdrProtocol.headerSize else { conn.cancel(); return }
                self.handlePacket(header: header, payload: Data(record.dropFirst(TxdrProtocol.headerSize)), generation: generation)
                self.receiveHeader(on: conn, generation: generation)
            }
            return
        }
        conn.receive(minimumIncompleteLength: TxdrProtocol.headerSize, maximumLength: TxdrProtocol.headerSize) { [weak self] content, _, _, error in
            guard let self else { return }
            guard self.activeConnection === conn, self.activeGeneration == generation else { return }
            self.sessionTraffic.record(content?.count ?? 0)
            self.receivePending = false
            if error != nil {
                conn.cancel()
                return
            }
            guard let data = content, let header = TxdrPacketHeader(data: data),
                  self.validIncomingHeader(header) else {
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
        conn.receive(minimumIncompleteLength: length, maximumLength: length) { [weak self] content, _, _, error in
            guard let self else { return }
            guard self.activeConnection === conn, self.activeGeneration == generation else { return }
            self.sessionTraffic.record(content?.count ?? 0)
            self.receivePending = false
            guard error == nil, let payload = content, payload.count == length else {
                conn.cancel()
                return
            }
            self.handlePacket(header: header, payload: payload, generation: generation)
            self.receiveHeader(on: conn, generation: generation)
        }
    }

    private func handlePacket(header: TxdrPacketHeader, payload: Data, generation: UInt64) -> VideoReceiveBudget.Ticket? {
        lastPeerPacketUs = MonotonicClock.nowMicros()
        guard let type = TxdrPacketType(rawValue: header.type) else { return nil }
        if pendingDisconnect != nil {
            if type == .hostDisconnectAck, payload.count == 4 {
                let status = payload.readLE(UInt16.self, at: 0)
                finishDisconnect(status == 0 ? .removed : .removalFailed)
            }
            return nil
        }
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
            if let ack = TxdrHelloAck(data: payload, headerFlags: header.flags) {
                isUsbSession = ack.transportActive == 1 && wirelessCrypto == nil
                hostSupportsWiredBitrate = wirelessCrypto == nil && (ack.transportActive == 1 || ack.transportActive == 2)
                    && ack.supportsWiredBitrate
                if hostSupportsWiredBitrate, let conn = activeConnection, !backgrounded, pendingDisconnect == nil,
                   let payload = TxdrWiredBitrate.encode(wiredBitrateOverride) {
                    sendWirePacket(type: .wiredBitrate, payload: payload, on: conn)
                }
                hostSupportsPCMAudioPreference = ack.supportsPCMAudioPreference
                hostAllowsPCMAudio = ack.audioEnabled
                if !hostAllowsPCMAudio { onAudioStopped?() }
                if hostSupportsPCMAudioPreference, let conn = activeConnection, !backgrounded, pendingDisconnect == nil {
                    sendWirePacket(type: .audioPreference, payload: PCMAudioPreference.encode(wantsPCMAudio), on: conn)
                }
                hostSupportsManualDisconnect = ack.supportsManualDisconnect
                hostSupportsVirtualKeyboard = ack.supportsVirtualKeyboard
                hostSupportsDisplayTargets = ack.supportsDisplayTargets
                if !ack.supportsDisplayTargets { recoverExtendedOnHandshake = false }
                hostSupportsInputText = ack.supportsInputText
                clockOffsetUs = Int64(recvUs) - Int64(ack.hostTimeUs)
                hasClockSync = true
                onConnectionStateChanged?(true, "Connected")
                onHelloAck?(ack)
            }

        case .displayTargets:
            if hostSupportsDisplayTargets, let targets = TxdrDisplayTarget.decodeList(payload) {
                onDisplayTargets?(targets)
            }

        case .displayTargetStatus:
            if hostSupportsDisplayTargets, let status = TxdrDisplayTargetStatus(data: payload) {
                if status.result == .active {
                    if status.id.isEmpty { recoverExtendedOnHandshake = false }
                    if let previous = knownDisplayStatus {
                        if previous.id != status.id || previous.outputWidth != status.outputWidth ||
                            previous.outputHeight != status.outputHeight {
                            onVideoSourceChanged?()
                        }
                    } else if !status.id.isEmpty {
                        onVideoSourceChanged?()
                    }
                    knownDisplayStatus = status
                }
                onDisplayTargetStatus?(status)
            }

        case .mouseRecenterStatus:
            if payload.count == 1 { onMouseRecenterStatus?(payload[payload.startIndex]) }
        case .inputTextResult:
            if payload.count == 9, payload.readLE(UInt64.self, at: 0) == pendingText?.sequence {
                finishText(payload[payload.startIndex + 8] == 0)
            }

        case .wirelessPairingInfo:
            if isUsbSession, usbPairingCallback != nil { finishUsbPairing(WirelessPairingDetails(payload: payload)) }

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
                  [TxdrVideoCodec.hevc8Bit.rawValue, TxdrVideoCodec.hevc10Bit.rawValue].contains(payload[payload.startIndex + 8]),
                  let meta = TxdrVideoFrameMeta(data: payload), meta.width > 0, meta.height > 0 else { return nil }
            guard let ticket = videoReceiveBudget.reserve(generation) else {
                let now = MonotonicClock.nowMicros()
                if now &- lastVideoRecoveryRequestUs >= 1_000_000 {
                    lastVideoRecoveryRequestUs = now
                    sendPacket(type: .keyframeReq, payload: Data())
                }
                return nil
            }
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

        case .audioPreference:
            if hostSupportsPCMAudioPreference, let enabled = PCMAudioPreference.decode(payload) {
                hostAllowsPCMAudio = enabled
                if !enabled { onAudioStopped?() }
            }

        case .audioPacket:
            guard wantsPCMAudio, hostAllowsPCMAudio, !backgrounded, pendingDisconnect == nil,
                  payload.count > TxdrProtocol.audioMetaSize, let meta = TxdrAudioMeta(data: payload),
                  meta.codec == 0, meta.sampleRate == 48000, meta.channels == 2, meta.bitsPerSample == 16,
                  Int(meta.frameSamples) * 4 == payload.count - TxdrProtocol.audioMetaSize else { return nil }
            let audioBytes = payload.subdata(in: TxdrProtocol.audioMetaSize..<payload.count)
            onAudioPacket?(meta, audioBytes)

        case .displayState:
            if payload.count >= 1, let state = TxdrDisplayPowerState(rawValue: payload[payload.startIndex]) {
                onDisplayState?(state)
            }
        case .desktopCapturePaused:
            if let state = TxdrDesktopCaptureState(payload: payload) { onDesktopCaptureState?(state) }

        default:
            break
        }
        return nil
    }
}
