import UIKit
import XCTest
import ImageIO
import CoreFoundation
@testable import TetherXDR

@MainActor
final class NativeCursorRenderingTests: XCTestCase {
    func testPhysicalPixelScalingHotspotRotationAndStableImageCache() throws {
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 300, height: 300))
        window.backgroundColor = .darkGray
        let overlay = HostCursorOverlayView(frame: window.bounds)
        window.addSubview(overlay)
        window.isHidden = false
        overlay.setVideoGeometry(size: CGSize(width: 200, height: 100), rotation: 0)
        overlay.setVideoVisible(true)
        let image = try cursorImage()
        overlay.setNativeImage(image)
        overlay.setNativePosition(try position(x: 0.25, y: 0.75, id: image.imageID))
        let layer = try XCTUnwrap(overlay.layer.sublayers?.last)
        XCTAssertFalse(layer.isHidden)
        XCTAssertEqual(layer.position.x, 75, accuracy: 0.01)
        XCTAssertEqual(layer.position.y, 187.5, accuracy: 0.01)
        XCTAssertEqual(layer.bounds.width, 6, accuracy: 0.01)
        XCTAssertEqual(layer.bounds.height, 4.8, accuracy: 0.01)
        XCTAssertEqual(layer.anchorPoint.x, 3.0 / 20.0, accuracy: 0.001)
        XCTAssertEqual(layer.anchorPoint.y, 5.0 / 16.0, accuracy: 0.001)
        let cached = try cgImage(contentsOf: layer)

        for i in 1...40 {
            overlay.setNativePosition(try position(x: Float(i) / 100, y: 0.5, id: image.imageID))
            let current = try cgImage(contentsOf: layer)
            XCTAssertTrue((current as AnyObject) === (cached as AnyObject), "Moves must reuse the decoded PNG image")
            XCTAssertTrue(layer.animationKeys()?.isEmpty ?? true)
        }
        XCTAssertEqual(layer.position.x, 120, accuracy: 0.01)
        overlay.setNativePosition(try position(x: 0.25, y: 0.75, id: image.imageID))
        overlay.setVideoGeometry(size: CGSize(width: 200, height: 100), rotation: 90)
        XCTAssertEqual(layer.position.x, 112.5, accuracy: 0.01)
        XCTAssertEqual(layer.position.y, 75, accuracy: 0.01)
        XCTAssertEqual(layer.bounds.width, 6, accuracy: 0.01)
        XCTAssertEqual(layer.bounds.height, 4.8, accuracy: 0.01)
        XCTAssertEqual(layer.transform.m34, 0, accuracy: 0.001)
        XCTAssertEqual(layer.transform.m11, 0, accuracy: 0.001)
        XCTAssertEqual(layer.transform.m12, 1, accuracy: 0.001)
        XCTAssertEqual(layer.transform.m21, -1, accuracy: 0.001)
        XCTAssertEqual(layer.transform.m22, 0, accuracy: 0.001)
        window.isHidden = true
    }

    func testAlphaVisibleMismatchAndExplicitReset() throws {
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 300, height: 200))
        let overlay = HostCursorOverlayView(frame: window.bounds)
        window.addSubview(overlay)
        window.isHidden = false
        overlay.setVideoGeometry(size: CGSize(width: 300, height: 200), rotation: 0)
        overlay.setVideoVisible(true)
        let image = try cursorImage()
        overlay.setNativeImage(image)
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        let layer = try XCTUnwrap(overlay.layer.sublayers?.last)
        let pixels = try cgImage(contentsOf: layer)
        XCTAssertEqual(pixels.width, 20)
        XCTAssertEqual(pixels.height, 16)
        let alpha = alphaBytes(pixels)
        XCTAssertTrue(alpha.contains(0), "PNG transparent pixels are retained")
        XCTAssertTrue(alpha.contains { (100...200).contains(Int($0)) }, "PNG partial alpha is retained")

        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID &+ 1))
        XCTAssertTrue(layer.isHidden)
        XCTAssertNotNil(layer.contents, "An image id mismatch clears the position while retaining the single image")
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        XCTAssertFalse(layer.isHidden, "A matching subsequent heartbeat restores the cached image")
        overlay.setVideoVisible(false)
        XCTAssertTrue(layer.isHidden)
        overlay.setVideoVisible(true)
        XCTAssertFalse(layer.isHidden, "The cached image and position return when video becomes visible")
        overlay.resetNativeCursor()
        XCTAssertTrue(layer.isHidden)
        XCTAssertNil(layer.contents)
        window.isHidden = true
    }

    func testBadDimensionsAndSetCursorNilDoNotCorruptNativeCache() throws {
        let overlay = HostCursorOverlayView(frame: CGRect(x: 0, y: 0, width: 300, height: 200))
        overlay.setVideoGeometry(size: CGSize(width: 300, height: 200), rotation: 0)
        overlay.setVideoVisible(true)
        let image = try cursorImage()
        overlay.setNativeImage(image)
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        let corrupted = imageData(id: 99, width: 19, height: 16, hotspotX: 3, hotspotY: 5,
                                  desktopWidth: 1000, desktopHeight: 500, png: image.png)
        let badImage = TxdrHostCursorImage(data: corrupted)
        XCTAssertNotNil(badImage, "Wire header dimensions are syntactically valid; PNG dimensions are checked at decode")
        overlay.setNativeImage(try XCTUnwrap(badImage))
        let layer = try XCTUnwrap(overlay.layer.sublayers?.compactMap { $0 as? CALayer }.last)
        XCTAssertNil(layer.contents)
        overlay.setNativeImage(image)
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        overlay.setCursor(nil)
        XCTAssertTrue(layer.isHidden, "Local cursor priority clears stale native position")
        XCTAssertNotNil(layer.contents, "Local cursor priority retains the latest native image for restoration")
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        XCTAssertFalse(layer.isHidden)
    }

    func testWindowsArrowFixtureAndSaveFullWindowEvidence() throws {
        guard let url = Bundle(for: NativeCursorRenderingTests.self).url(forResource: "windows-arrow", withExtension: "bin") else {
            throw XCTSkip("Windows CI fixture is not present in this local checkout")
        }
        let image = try XCTUnwrap(TxdrHostCursorImage(data: Data(contentsOf: url)))
        XCTAssertEqual(image.imageID, 1)
        XCTAssertEqual(image.desktopWidth, 1920)
        XCTAssertEqual(image.desktopHeight, 1080)
        let scene = try XCTUnwrap(
            UIApplication.shared.connectedScenes
                .compactMap { $0 as? UIWindowScene }
                .first { $0.activationState == .foregroundActive },
            "The hosted app must have an active UIWindowScene"
        )
        let window = UIWindow(windowScene: scene)
        let root = UIViewController()
        window.rootViewController = root
        window.makeKeyAndVisible()
        root.loadViewIfNeeded()
        root.view.frame = window.bounds
        root.view.backgroundColor = UIColor(white: 0.12, alpha: 1)
        let overlay = HostCursorOverlayView(frame: root.view.bounds)
        root.view.addSubview(overlay)
        root.view.setNeedsLayout()
        root.view.layoutIfNeeded()
        overlay.setVideoGeometry(size: CGSize(width: 1920, height: 1080), rotation: 0)
        overlay.setVideoVisible(true)
        overlay.setNativeImage(image)
        overlay.setNativePosition(try position(x: 0.5, y: 0.5, id: image.imageID))
        window.layoutIfNeeded()

        let native = try XCTUnwrap(overlay.layer.sublayers?.last)
        let source = try cgImage(contentsOf: native)
        XCTAssertEqual(source.width, Int(image.width))
        XCTAssertEqual(source.height, Int(image.height))
        XCTAssertEqual(native.anchorPoint.x, CGFloat(image.hotspotX) / CGFloat(image.width), accuracy: 0.001)
        XCTAssertEqual(native.anchorPoint.y, CGFloat(image.hotspotY) / CGFloat(image.height), accuracy: 0.001)
        XCTAssertEqual(native.position.x, window.bounds.midX, accuracy: 0.1)
        XCTAssertEqual(native.position.y, window.bounds.midY, accuracy: 0.1)
        XCTAssertFalse(native.isHidden)

        let format = UIGraphicsImageRendererFormat()
        format.scale = UIScreen.main.nativeScale
        format.opaque = true
        let capture = UIGraphicsImageRenderer(bounds: window.bounds, format: format).image { _ in
            _ = window.drawHierarchy(in: window.bounds, afterScreenUpdates: true)
        }
        XCTAssertTrue(hasCursorPixels(capture, near: CGPoint(x: window.bounds.midX, y: window.bounds.midY),
                                      scale: format.scale, radius: 160, baseline: 31),
                      "The native cursor pixels must be visible in the real window render")
        let png = try XCTUnwrap(capture.pngData())
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        try FileManager.default.createDirectory(at: documents, withIntermediateDirectories: true)
        let evidence = documents.appendingPathComponent("Build50-Cursor.png")
        try png.write(to: evidence, options: .atomic)
        let captured = try XCTUnwrap(CGImageSourceCreateWithData(png as CFData, nil))
        let captureImage = try XCTUnwrap(CGImageSourceCreateImageAtIndex(captured, 0, nil))
        XCTAssertEqual(captureImage.width, Int(window.bounds.width * format.scale))
        XCTAssertEqual(captureImage.height, Int(window.bounds.height * format.scale))
        let attachment = XCTAttachment(image: capture)
        attachment.name = "Build50 Windows native cursor full window"
        attachment.lifetime = .keepAlways
        add(attachment)
        window.isHidden = true
        window.rootViewController = nil
    }

    private func cursorImage() throws -> TxdrHostCursorImage {
        let renderer = UIGraphicsImageRenderer(size: CGSize(width: 20, height: 16), format: {
            let f = UIGraphicsImageRendererFormat()
            f.scale = 1
            f.opaque = false
            return f
        }())
        let bitmap = renderer.image { context in
            UIColor.clear.setFill()
            context.fill(CGRect(x: 0, y: 0, width: 20, height: 16))
            UIColor(red: 1, green: 0.1, blue: 0.1, alpha: 0.55).setFill()
            context.fill(CGRect(x: 3, y: 5, width: 13, height: 9))
            UIColor(red: 0.1, green: 0.8, blue: 1, alpha: 1).setFill()
            context.fill(CGRect(x: 3, y: 5, width: 5, height: 4))
        }
        let png = try XCTUnwrap(bitmap.pngData())
        return try XCTUnwrap(TxdrHostCursorImage(data: imageData(id: 42, width: 20, height: 16,
                                                                   hotspotX: 3, hotspotY: 5,
                                                                   desktopWidth: 1000, desktopHeight: 500,
                                                                   png: png)))
    }

    private func imageData(id: UInt32, width: UInt16, height: UInt16, hotspotX: UInt16,
                           hotspotY: UInt16, desktopWidth: UInt16, desktopHeight: UInt16,
                           png: Data) -> Data {
        var data = Data()
        data.appendLE(id); data.appendLE(width); data.appendLE(height)
        data.appendLE(hotspotX); data.appendLE(hotspotY)
        data.appendLE(desktopWidth); data.appendLE(desktopHeight)
        data.append(png)
        return data
    }

    private func position(x: Float, y: Float, id: UInt32) throws -> TxdrHostCursorPosition {
        var data = Data()
        data.appendLE(UInt32(1)); data.appendLE(x.bitPattern); data.appendLE(y.bitPattern); data.appendLE(id)
        return try XCTUnwrap(TxdrHostCursorPosition(data: data))
    }

    private func alphaBytes(_ image: CGImage) -> [UInt8] {
        var rgba = [UInt8](repeating: 0, count: image.width * image.height * 4)
        rgba.withUnsafeMutableBytes { buffer in
            let context = CGContext(data: buffer.baseAddress, width: image.width, height: image.height,
                                    bitsPerComponent: 8, bytesPerRow: image.width * 4,
                                    space: CGColorSpaceCreateDeviceRGB(),
                                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
            context.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        }
        return stride(from: 3, to: rgba.count, by: 4).map { rgba[$0] }
    }

    private func cgImage(contentsOf layer: CALayer) throws -> CGImage {
        let contents = try XCTUnwrap(layer.contents)
        return contents as! CGImage
    }

    private func hasCursorPixels(_ image: UIImage, near point: CGPoint, scale: CGFloat,
                                 radius: CGFloat, baseline: UInt8) -> Bool {
        guard let bitmap = image.cgImage, let data = bitmap.dataProvider?.data,
              let bytes = CFDataGetBytePtr(data) else { return false }
        let pixelBytes = bitmap.bitsPerPixel / 8
        guard pixelBytes >= 3 else { return false }
        let centerX = Int(point.x * scale), centerY = Int(point.y * scale)
        let radiusPixels = Int(radius * scale)
        for y in max(0, centerY - radiusPixels)..<min(bitmap.height, centerY + radiusPixels) {
            for x in max(0, centerX - radiusPixels)..<min(bitmap.width, centerX + radiusPixels) {
                let offset = y * bitmap.bytesPerRow + x * pixelBytes
                if (0..<3).contains(where: { abs(Int(bytes[offset + $0]) - Int(baseline)) > 24 }) {
                    return true
                }
            }
        }
        return false
    }
}
