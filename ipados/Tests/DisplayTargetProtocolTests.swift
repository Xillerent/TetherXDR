import Foundation

@main
struct DisplayTargetProtocolTests {
    static func main() {
        let hello = TxdrHelloReq(nativeWidth: 2420, nativeHeight: 1668, maxRefreshHz: 120,
                                 scaleX100: 200, capabilityFlags: 0, edrHeadroomX100: 100, deviceName: "iPad")
        let legacyHello = hello.encode()
        var mouseAck = Data(repeating: 0, count: TxdrProtocol.helloAckSize)
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseInput == false)
        mouseAck[11] = 0x10
        precondition(TxdrHelloAck(data: mouseAck)?.supportsMouseInput == true)
        let mouse = TxdrMouseEvent(x: 0.5, y: 1, buttons: 3).encode()
        precondition(Array(mouse) == [0, 0, 0, 0x3f, 0, 0, 0x80, 0x3f, 3])
        precondition(TxdrPacketType.inputMouse.rawValue == 0x003A)
        var cursorBytes = Data([0xfe, 0xff, 0xff, 0xff, 0, 0, 0x80, 0x3e, 0, 0, 0x40, 0x3f, 3])
        let cursor = TxdrHostCursor(data: cursorBytes)!
        precondition(cursor.sequence == UInt32.max - 1 && cursor.x == 0.25 && cursor.y == 0.75 && cursor.shape == 3)
        precondition(TxdrHostCursor(data: Data(cursorBytes.dropLast())) == nil)
        cursorBytes[12] = 0
        precondition(TxdrHostCursor(data: cursorBytes)?.shape == 0)
        cursorBytes[12] = 11
        precondition(TxdrHostCursor(data: cursorBytes) == nil)
        cursorBytes[12] = 1
        cursorBytes.replaceSubrange(4..<8, with: [0, 0, 0xc0, 0x7f])
        precondition(TxdrHostCursor(data: cursorBytes) == nil)
        var cursorHello = hello
        cursorHello.capabilityFlags = TxdrHelloReq.webRTCCursorOverlayCapability
        precondition(cursorHello.encode().readLE(UInt32.self, at: 8) == 0x80)
        cursorHello.capabilityFlags |= TxdrHelloReq.webRTCNativeCursorCapability
        precondition(cursorHello.encode().readLE(UInt32.self, at: 8) == 0x180)
        var imageHeader = Data()
        imageHeader.appendLE(UInt32(37))
        for value in [UInt16(32), 48, 3, 5, 2560, 1440] { imageHeader.appendLE(value) }
        let signature = Data([137, 80, 78, 71, 13, 10, 26, 10])
        let image = TxdrHostCursorImage(data: imageHeader + signature)!
        precondition(image.imageID == 37 && image.hotspotX == 3 && image.hotspotY == 5)
        precondition(image.desktopWidth == 2560 && image.desktopHeight == 1440 && image.png == signature)
        precondition(TxdrHostCursorImage(data: imageHeader) == nil)
        imageHeader[8] = 32
        precondition(TxdrHostCursorImage(data: imageHeader + signature) == nil)
        var point = Data()
        point.appendLE(UInt32(19))
        point.appendLE(Float(0.75).bitPattern)
        point.appendLE(Float(0.25).bitPattern)
        point.appendLE(UInt32(37))
        let native = TxdrHostCursorPosition(data: point)!
        precondition(native.imageID == 37 && native.sequence == 19 && native.x == 0.75 && native.y == 0.25)
        point[12] = 0
        precondition(TxdrHostCursorPosition(data: point)?.imageID == 0)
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
