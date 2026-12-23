import Foundation

@main
struct DisplayTargetProtocolTests {
    static func main() {
        let hello = TxdrHelloReq(nativeWidth: 2420, nativeHeight: 1668, maxRefreshHz: 120,
                                 scaleX100: 200, capabilityFlags: 0, edrHeadroomX100: 100, deviceName: "iPad")
        let legacyHello = hello.encode()
        let defaultsName = "TetherXDR.tests.audio." + UUID().uuidString
        let defaults = UserDefaults(suiteName: defaultsName)!
        defer { defaults.removePersistentDomain(forName: defaultsName) }
        precondition(!PCMAudioPreference.load(from: defaults), "New installations must opt in")
        defaults.set(true, forKey: PCMAudioPreference.key)
        precondition(PCMAudioPreference.load(from: defaults))
        defaults.set(false, forKey: PCMAudioPreference.key)
        precondition(!PCMAudioPreference.load(from: defaults))
        precondition(TxdrPacketType.audioPreference.rawValue == 0x21)
        precondition(TxdrPacketType.wiredBitrate.rawValue == 0x005A)
        precondition(TxdrWiredBitrate.encode(-1) == nil && TxdrWiredBitrate.encode(5001) == nil)
        precondition(TxdrWiredBitrate.encode(0) == Data([0, 0]))
        precondition(TxdrWiredBitrate.encode(5000) == Data([0x88, 0x13]))
        for value in [0, 1, 500, 501, 5000] {
            precondition(TxdrWiredBitrate.decode(TxdrWiredBitrate.encode(value)!) == value)
        }
        precondition(TxdrWiredBitrate.decode(Data([1])) == nil)
        precondition(TxdrWiredBitrate.decode(Data([0x89, 0x13])) == nil)
        precondition(TxdrWiredBitrate.decode(Data([0, 0, 0])) == nil)
        precondition(!TxdrWiredBitrate.requiresConfirmation(from: 0, to: 500))
        precondition(TxdrWiredBitrate.requiresConfirmation(from: 500, to: 501))
        precondition(!TxdrWiredBitrate.requiresConfirmation(from: 5000, to: 4999))
        precondition(!TxdrWiredBitrate.requiresConfirmation(from: 501, to: 501))
        precondition(!TxdrWiredBitrate.requiresConfirmation(from: 5000, to: 0))
        precondition(TxdrHelloAck(data: Data(repeating: 0, count: TxdrProtocol.helloAckSize),
                                  headerFlags: 0x8000_0000)?.supportsWiredBitrate == true)
        precondition(TxdrHelloAck(data: Data(repeating: 0, count: TxdrProtocol.helloAckSize),
                                  headerFlags: 0x7FFF_FFFF)?.supportsWiredBitrate == false)
        let wiredDefaultsName = "TetherXDR.tests.wired." + UUID().uuidString
        let wiredDefaults = UserDefaults(suiteName: wiredDefaultsName)!
        defer { wiredDefaults.removePersistentDomain(forName: wiredDefaultsName) }
        precondition(TxdrWiredBitrate.load(from: wiredDefaults) == 0)
        TxdrWiredBitrate.save(5000, to: wiredDefaults)
        precondition(TxdrWiredBitrate.load(from: wiredDefaults) == 5000)
        TxdrWiredBitrate.save(5001, to: wiredDefaults)
        precondition(TxdrWiredBitrate.load(from: wiredDefaults) == 5000)
        TxdrWiredBitrate.save(0, to: wiredDefaults)
        precondition(TxdrWiredBitrate.load(from: wiredDefaults) == 0)
        precondition(PCMAudioPreference.decode(Data()) == nil)
        precondition(PCMAudioPreference.decode(Data([2])) == nil)
        precondition(PCMAudioPreference.decode(Data([1, 0])) == nil)
        for enabled in [false, true] {
            precondition(PCMAudioPreference.decode(PCMAudioPreference.encode(enabled)) == enabled)
        }
        var audioAck = Data(repeating: 0, count: TxdrProtocol.helloAckSize)
        precondition(TxdrHelloAck(data: audioAck)?.supportsPCMAudioPreference == false)
        audioAck[11] = 0x40
        precondition(TxdrHelloAck(data: audioAck)?.supportsPCMAudioPreference == true)
        precondition(TxdrHelloAck(data: audioAck)?.audioEnabled == false)
        audioAck[9] = 1
        precondition(TxdrHelloAck(data: audioAck)?.audioEnabled == true)
        precondition(TxdrPacketType.inputMouseRecenter.rawValue == 0x003E)
        precondition(TxdrPacketType.mouseRecenterStatus.rawValue == 0x003F)
        let recenterAck = Data(repeating: 0, count: TxdrProtocol.helloAckSize)
        precondition(TxdrHelloAck(data: recenterAck, headerFlags: 0)?.supportsMouseRecenter == false)
        precondition(TxdrHelloAck(data: recenterAck, headerFlags: 4)?.supportsMouseRecenter == true)
        precondition(TxdrHelloAck(data: recenterAck, headerFlags: 2)?.supportsMouseRecenter == false)
        var mouseAck = Data(repeating: 0, count: TxdrProtocol.helloAckSize)
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseInput == false)
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseSideButtons == false)
        mouseAck[11] = 0xB0
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseSideButtons == true)
        precondition(TxdrHelloAck(data: mouseAck)?.supportsPCMAudioPreference == false)
        mouseAck[11] = 0x10
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseInput == true)
        mouseAck[11] |= 0x20
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseButtonOnly == true)
        let mouse = TxdrMouseEvent(x: 0.5, y: 1, buttons: 3).encode()
        precondition(Array(mouse) == [0, 0, 0, 0x3f, 0, 0, 0x80, 0x3f, 3])
        let mouseButtonOnly = TxdrMouseEvent(x: .nan, y: .nan, buttons: 4).encode()
        precondition(mouseButtonOnly.readLE(UInt32.self, at: 0) == Float.nan.bitPattern &&
                     mouseButtonOnly.readLE(UInt32.self, at: 4) == Float.nan.bitPattern && mouseButtonOnly[8] == 4)
        precondition(TxdrPacketType.inputMouse.rawValue == 0x003A)
        precondition(TxdrPacketType.desktopCapturePaused.rawValue == 0x0059)
        precondition(TxdrDesktopCaptureState(payload: Data([1])) == .paused)
        precondition(TxdrDesktopCaptureState(payload: Data([0])) == .restored)
        precondition(TxdrDesktopCaptureState(payload: Data([2])) == nil)
        precondition(TxdrDesktopCaptureState(payload: Data([1, 0])) == nil)
        precondition(TxdrDesktopCaptureState(payload: Data()) == nil)
        let webRTCHello = hello.encode(webRTCQuality: TxdrWebRTCQuality(width: 1280, height: 720, fps: 30, colorQuality: 1))
        precondition(legacyHello.count == 80 && webRTCHello.prefix(80) == legacyHello && webRTCHello.count == 88)
        precondition(webRTCHello.readLE(UInt16.self, at: 80) == 1280 &&
                     webRTCHello.readLE(UInt16.self, at: 82) == 720 &&
                     webRTCHello.readLE(UInt16.self, at: 84) == 30 &&
                     webRTCHello.readLE(UInt16.self, at: 86) == 1)
        let customWebRTC = hello.encode(webRTCQuality: .init(width: 1280, height: 720, fps: 30,
                                                             colorQuality: 1, targetBitrateMbps: 20))
        precondition(customWebRTC.count == 90 && customWebRTC.prefix(88) == webRTCHello &&
                     customWebRTC.readLE(UInt16.self, at: 88) == 20)
        var immediateHello = hello
        immediateHello.capabilityFlags = TxdrHelloReq.webRTCImmediatePlayoutCapability
        let immediateWebRTC = immediateHello.encode(webRTCQuality: .init())
        precondition(immediateWebRTC.count == 88 &&
                     immediateWebRTC.readLE(UInt32.self, at: 8) == 0x40)

        let clientStats = TxdrClientStats(fps: 118, decodeUs: 1, renderUs: 2, transferUs: 3, droppedFrames: 4,
                                         decoderIsHw: 1, thermalState: 0, outputFlags: 0, outputWidth: 2420,
                                         outputHeight: 1668, vsyncHz: 120, decodedFps: 119, submittedFps: 118,
                                         lowPowerMode: false, queueWaitUs: 5)
        let feedback = TxdrWebRTCNetworkStats(rttUs: 12_000, videoLossPpm: UInt32.max,
                                             receivedVideoKbps: 9_500, jitterBufferUs: 3_000)
        let extended = clientStats.encode(webRTCNetwork: feedback)
        precondition(extended.count == 61 && extended.prefix(45) == clientStats.encode())
        precondition(extended.readLE(UInt32.self, at: 45) == 12_000 &&
                     extended.readLE(UInt32.self, at: 49) == UInt32.max &&
                     extended.readLE(UInt32.self, at: 53) == 9_500 &&
                     extended.readLE(UInt32.self, at: 57) == 3_000)
        var link = Data(repeating: 0, count: 48)
        link[44] = 3
        link[45] = 60
        precondition(TxdrLinkDiagnostics(data: link.prefix(44))?.adaptationState == nil)
        precondition(TxdrLinkDiagnostics(data: link)?.adaptationState == .congestion)
        precondition(TxdrLinkDiagnostics(data: link)?.adaptiveSendFPS == 60)

        let id = #"\\.\DISPLAY1"#
        var target = Data()
        target.appendLE(UInt16(1))
        appendString(id, size: 32, to: &target)
        appendString("主屏幕", size: 96, to: &target)
        for value in [UInt16(2560), 1440, 125, 120] { target.appendLE(value) }
        target.append(3)
        let descriptors = TxdrDisplayTarget.decodeList(target)!
        precondition(descriptors.count == 1)
        precondition(descriptors[0].id == id && descriptors[0].name == "主屏幕")
        precondition(descriptors[0].scale == 125 && descriptors[0].isPrimary && descriptors[0].isHDR)
        precondition(TxdrDisplayTarget.decodeList(target.dropLast()) == nil)

        let selection = TxdrDisplaySelection(id: id, width: 1920, height: 1080, scale: 150)
        let request = selection.encode(requestID: 7)
        precondition(request.count == 42)
        precondition(request.readLE(UInt32.self, at: 0) == 7)
        precondition(request.readLE(UInt16.self, at: 36) == 1920)
        precondition(request.readLE(UInt16.self, at: 40) == 150)

        let recovery = TxdrDisplaySelection().encode(requestID: TxdrDisplaySelection.recoveryRequestID)
        precondition(recovery.count == 42)
        precondition(recovery.readLE(UInt32.self, at: 0) == UInt32.max)
        precondition(recovery.dropFirst(4).allSatisfy { $0 == 0 })

        var reply = Data()
        reply.appendLE(UInt32(7))
        appendString(id, size: 32, to: &reply)
        for value in [UInt16(2560), 1440, 1920, 1080, 150] { reply.appendLE(value) }
        reply.append(0)
        let status = TxdrDisplayTargetStatus(data: reply)!
        precondition(status.selection == selection && status.result == .active)
        let size = status.presentationSize(in: CGSize(width: 1210, height: 834), nativeScale: 2)!
        precondition(size.width == 640 && size.height == 360)
        let smaller = status.presentationSize(in: CGSize(width: 300, height: 120), nativeScale: 2)!
        precondition(abs(smaller.height - 120) < 0.01)
        precondition(abs(smaller.width / smaller.height - 16.0 / 9.0) < 0.001)

        var diagnostics = Data(repeating: 0, count: 36)
        let legacy = TxdrLinkDiagnostics(data: diagnostics)!
        precondition(legacy.hasCanonicalVerdict && legacy.roundTripUs == nil && legacy.retransmitPpm == nil)
        diagnostics.appendLE(UInt32(24_000))
        diagnostics.appendLE(UInt32(0))
        let connected = TxdrLinkDiagnostics(data: diagnostics)!
        precondition(connected.roundTripUs == 24_000 && connected.retransmitPpm == 0)
        diagnostics.replaceSubrange(36..<44, with: [0, 0, 0, 0, 255, 255, 255, 255])
        let unknown = TxdrLinkDiagnostics(data: diagnostics)!
        precondition(unknown.roundTripUs == nil && unknown.retransmitPpm == nil)
        print("Display target wire format and aspect fit passed")
    }

    private static func appendString(_ string: String, size: Int, to data: inout Data) {
        let bytes = Array(string.utf8)
        precondition(bytes.count < size)
        data.append(contentsOf: bytes)
        data.append(contentsOf: repeatElement(UInt8(0), count: size - bytes.count))
    }
}
