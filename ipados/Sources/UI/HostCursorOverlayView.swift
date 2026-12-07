import UIKit
import QuartzCore
import ImageIO

/// A passive host-mouse cursor drawn above the WebRTC image.
/// It does not participate in hit testing or receive input.
final class HostCursorOverlayView: UIView {
    private let cursorLayer = CAShapeLayer()
    private let cursorHighlightLayer = CAShapeLayer()
    private let nativeImageLayer = CALayer()
    private var videoSize = CGSize.zero
    private var videoRotation = 0
    private var cursor: TxdrHostCursor?
    private var renderedShape: UInt8?
    private var nativeImageID: UInt32?
    private var nativeCGImage: CGImage?
    private var nativeCursor: TxdrHostCursorPosition?
    private var nativeDesktopSize = CGSize.zero
    private var nativeHotspot = CGPoint.zero
    private static let glyphs = (0...10).map { cursorShape(UInt8($0)) }

    override init(frame: CGRect) {
        super.init(frame: frame)
        isUserInteractionEnabled = false
        backgroundColor = .clear
        isOpaque = false
        clipsToBounds = true
        layer.addSublayer(cursorLayer)
        layer.addSublayer(cursorHighlightLayer)
        layer.addSublayer(nativeImageLayer)
        nativeImageLayer.isHidden = true
        nativeImageLayer.contentsGravity = .resize
        cursorLayer.fillColor = UIColor.white.cgColor
        cursorLayer.strokeColor = UIColor.black.cgColor
        cursorLayer.lineWidth = 3.5
        cursorLayer.lineJoin = .round
        cursorLayer.lineCap = .round
        cursorLayer.isHidden = true
        cursorHighlightLayer.fillColor = UIColor.clear.cgColor
        cursorHighlightLayer.strokeColor = UIColor.white.cgColor
        cursorHighlightLayer.lineWidth = 1.5
        cursorHighlightLayer.lineJoin = .round
        cursorHighlightLayer.lineCap = .round
        cursorHighlightLayer.isHidden = true
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    func setCursor(_ cursor: TxdrHostCursor?) {
        self.cursor = cursor
        if cursor == nil { clearNativePosition() }
        redraw()
    }

    /// Installs and decodes one bounded PNG. Position updates never decode or replace its contents.
    func setNativeImage(_ image: TxdrHostCursorImage) {
        clearNativePosition()
        guard image.png.count <= TxdrHostCursorImage.maxPayloadSize,
              image.width > 0, image.height > 0,
              image.desktopWidth > 1, image.desktopHeight > 1,
              image.hotspotX < image.width, image.hotspotY < image.height,
              let source = CGImageSourceCreateWithData(image.png as CFData, nil),
              let properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
              let pixelWidth = properties[kCGImagePropertyPixelWidth] as? Int,
              let pixelHeight = properties[kCGImagePropertyPixelHeight] as? Int,
              pixelWidth == Int(image.width), pixelHeight == Int(image.height),
              pixelWidth <= 256, pixelHeight <= 256,
              let decoded = CGImageSourceCreateImageAtIndex(source, 0, [kCGImageSourceShouldCacheImmediately: true] as CFDictionary),
              decoded.width == pixelWidth, decoded.height == pixelHeight else {
            resetNativeCursor()
            return
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        nativeImageLayer.isHidden = true
        nativeImageID = image.imageID
        nativeCGImage = decoded
        nativeDesktopSize = CGSize(width: CGFloat(image.desktopWidth), height: CGFloat(image.desktopHeight))
        nativeHotspot = CGPoint(x: CGFloat(image.hotspotX), y: CGFloat(image.hotspotY))
        nativeImageLayer.contents = decoded
        nativeImageLayer.contentsScale = 1
        nativeCursor = nil
        nativeImageLayer.isHidden = true
        CATransaction.commit()
        redraw()
    }

    /// Updates only the cached layer transform/position; x and y are normalized desktop coordinates.
    func setNativePosition(_ position: TxdrHostCursorPosition?) {
        guard let position else {
            clearNativePosition()
            return
        }
        guard position.imageID != 0 else {
            clearNativePosition()
            return
        }
        guard position.x.isFinite, position.y.isFinite,
              (0...1).contains(position.x), (0...1).contains(position.y),
              position.imageID == nativeImageID else {
            clearNativePosition()
            return
        }
        nativeCursor = position
        redrawNativeCursor()
    }

    /// Invalidates the native cursor and releases its decoded image.
    func resetNativeCursor() {
        nativeCursor = nil
        nativeImageID = nil
        nativeCGImage = nil
        nativeDesktopSize = .zero
        nativeHotspot = .zero
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        nativeImageLayer.contents = nil
        nativeImageLayer.isHidden = true
        nativeImageLayer.transform = CATransform3DIdentity
        CATransaction.commit()
    }

    private func clearNativePosition() {
        nativeCursor = nil
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        nativeImageLayer.isHidden = true
        CATransaction.commit()
    }

    func setVideoGeometry(size: CGSize, rotation: Int) {
        guard size != videoSize || rotation != videoRotation else { return }
        videoSize = size
        videoRotation = ((rotation % 360) + 360) % 360
        redraw()
    }

    func setVideoVisible(_ visible: Bool) {
        isHidden = !visible
        if !visible {
            cursor = nil
            clearCursorLayer()
            hideNativeLayer()
            return
        }
        redraw()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        redraw()
    }

    private func redraw() {
        guard !isHidden, let cursor, cursor.shape != 0,
              bounds.width > 0, bounds.height > 0,
              videoSize.width > 0, videoSize.height > 0 else {
            clearCursorLayer()
            redrawNativeCursor()
            return
        }

        let rotated = videoRotation == 90 || videoRotation == 270
        let contentWidth = rotated ? videoSize.height : videoSize.width
        let contentHeight = rotated ? videoSize.width : videoSize.height
        let fit = min(bounds.width / contentWidth, bounds.height / contentHeight)
        guard fit.isFinite, fit > 0 else { clearCursorLayer(); return }
        let content = CGRect(x: (bounds.width - contentWidth * fit) / 2,
                             y: (bounds.height - contentHeight * fit) / 2,
                             width: contentWidth * fit, height: contentHeight * fit)

        var x = min(max(CGFloat(cursor.x), 0), 1)
        var y = min(max(CGFloat(cursor.y), 0), 1)
        switch videoRotation {
        case 90: (x, y) = (1 - y, x)
        case 180: (x, y) = (1 - x, 1 - y)
        case 270: (x, y) = (y, 1 - x)
        default: break
        }

        guard Int(cursor.shape) < Self.glyphs.count else { clearCursorLayer(); return }
        let (path, hotspot) = Self.glyphs[Int(cursor.shape)]
        guard let path else { clearCursorLayer(); return }
        let point = CGPoint(x: content.minX + x * content.width, y: content.minY + y * content.height)
        let origin = CGPoint(x: point.x - hotspot.x, y: point.y - hotspot.y)
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        if renderedShape != cursor.shape {
            cursorLayer.path = path.cgPath
            cursorLayer.bounds = CGRect(origin: .zero, size: CGSize(width: 24, height: 28))
            cursorHighlightLayer.path = Self.hasOpenStroke(cursor.shape) ? path.cgPath : nil
            cursorHighlightLayer.bounds = cursorLayer.bounds
            renderedShape = cursor.shape
        }
        let position = CGPoint(x: origin.x + 12, y: origin.y + 14)
        cursorLayer.position = position
        cursorLayer.isHidden = false
        cursorHighlightLayer.position = position
        cursorHighlightLayer.isHidden = !Self.hasOpenStroke(cursor.shape)
        CATransaction.commit()
        redrawNativeCursor()
    }

    private func redrawNativeCursor() {
        guard !isHidden, let position = nativeCursor, let image = nativeCGImage,
              let imageID = nativeImageID, imageID == position.imageID,
              bounds.width > 0, bounds.height > 0,
              videoSize.width > 0, videoSize.height > 0,
              nativeDesktopSize.width > 0, nativeDesktopSize.height > 0 else {
            hideNativeLayer()
            return
        }
        let rotated = videoRotation == 90 || videoRotation == 270
        let contentWidth = rotated ? videoSize.height : videoSize.width
        let contentHeight = rotated ? videoSize.width : videoSize.height
        let fit = min(bounds.width / contentWidth, bounds.height / contentHeight)
        guard fit.isFinite, fit > 0 else { hideNativeLayer(); return }
        let content = CGRect(x: (bounds.width - contentWidth * fit) / 2,
                             y: (bounds.height - contentHeight * fit) / 2,
                             width: contentWidth * fit, height: contentHeight * fit)
        var x = CGFloat(position.x)
        var y = CGFloat(position.y)
        switch videoRotation {
        case 90: (x, y) = (1 - y, x)
        case 180: (x, y) = (1 - x, 1 - y)
        case 270: (x, y) = (y, 1 - x)
        default: break
        }
        let mappedDesktopWidth = rotated ? nativeDesktopSize.height : nativeDesktopSize.width
        let mappedDesktopHeight = rotated ? nativeDesktopSize.width : nativeDesktopSize.height
        let scale = min(content.width / mappedDesktopWidth, content.height / mappedDesktopHeight)
        guard scale.isFinite, scale > 0 else { hideNativeLayer(); return }
        let point = CGPoint(x: content.minX + x * content.width, y: content.minY + y * content.height)
        let width = CGFloat(image.width) * scale
        let height = CGFloat(image.height) * scale
        let anchor = CGPoint(x: nativeHotspot.x / CGFloat(image.width), y: nativeHotspot.y / CGFloat(image.height))
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        nativeImageLayer.bounds = CGRect(origin: .zero, size: CGSize(width: width, height: height))
        nativeImageLayer.anchorPoint = anchor
        nativeImageLayer.position = point
        nativeImageLayer.transform = CATransform3DMakeRotation(CGFloat(videoRotation) * .pi / 180, 0, 0, 1)
        nativeImageLayer.isHidden = false
        CATransaction.commit()
    }

    private func hideNativeLayer() {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        nativeImageLayer.isHidden = true
        CATransaction.commit()
    }

    private func clearCursorLayer() {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        cursorLayer.path = nil
        cursorLayer.isHidden = true
        cursorHighlightLayer.path = nil
        cursorHighlightLayer.isHidden = true
        renderedShape = nil
        CATransaction.commit()
    }

    private static func cursorShape(_ shape: UInt8) -> (UIBezierPath?, CGPoint) {
        let p = UIBezierPath()
        switch shape {
        case 1: // Arrow, hotspot at the tip.
            p.move(to: CGPoint(x: 1, y: 1)); p.addLine(to: CGPoint(x: 1, y: 22))
            p.addLine(to: CGPoint(x: 6.5, y: 17)); p.addLine(to: CGPoint(x: 10.5, y: 27))
            p.addLine(to: CGPoint(x: 14.5, y: 25.5)); p.addLine(to: CGPoint(x: 10.5, y: 15.5))
            p.addLine(to: CGPoint(x: 18, y: 15)); p.close()
            return (p, CGPoint(x: 1, y: 1))
        case 2: // Text I-beam.
            p.move(to: CGPoint(x: 8, y: 2)); p.addLine(to: CGPoint(x: 16, y: 2))
            p.move(to: CGPoint(x: 12, y: 2)); p.addLine(to: CGPoint(x: 12, y: 26))
            p.move(to: CGPoint(x: 8, y: 26)); p.addLine(to: CGPoint(x: 16, y: 26))
            return (p, CGPoint(x: 12, y: 14))
        case 3: // Link hand.
            p.move(to: CGPoint(x: 8, y: 26)); p.addLine(to: CGPoint(x: 5, y: 15))
            p.addQuadCurve(to: CGPoint(x: 8, y: 14), controlPoint: CGPoint(x: 6, y: 12))
            p.addLine(to: CGPoint(x: 10, y: 18)); p.addLine(to: CGPoint(x: 10, y: 7))
            p.addQuadCurve(to: CGPoint(x: 13, y: 7), controlPoint: CGPoint(x: 11.5, y: 5.5))
            p.addLine(to: CGPoint(x: 13, y: 16)); p.addLine(to: CGPoint(x: 15, y: 9))
            p.addQuadCurve(to: CGPoint(x: 18, y: 10), controlPoint: CGPoint(x: 16.5, y: 8))
            p.addLine(to: CGPoint(x: 17, y: 17)); p.addLine(to: CGPoint(x: 19, y: 14))
            p.addQuadCurve(to: CGPoint(x: 22, y: 16), controlPoint: CGPoint(x: 20.5, y: 12.5))
            p.addLine(to: CGPoint(x: 19, y: 24)); p.addQuadCurve(to: CGPoint(x: 15, y: 27), controlPoint: CGPoint(x: 17, y: 28))
            p.close()
            return (p, CGPoint(x: 12, y: 7))
        case 4: // Crosshair.
            p.move(to: CGPoint(x: 12, y: 1)); p.addLine(to: CGPoint(x: 12, y: 27))
            p.move(to: CGPoint(x: 1, y: 14)); p.addLine(to: CGPoint(x: 23, y: 14))
            return (p, CGPoint(x: 12, y: 14))
        case 5, 6, 7, 8, 9: // Resize cursors.
            let vertical = shape == 6
            let diagonal = shape == 7 || shape == 8
            let opposite = shape == 8
            if diagonal {
                let a = opposite ? CGPoint(x: 21, y: 3) : CGPoint(x: 3, y: 3)
                let b = opposite ? CGPoint(x: 3, y: 25) : CGPoint(x: 21, y: 25)
                p.move(to: a); p.addLine(to: b)
                Self.addArrowHead(p, at: a, toward: b)
                Self.addArrowHead(p, at: b, toward: a)
            } else {
                let a = vertical ? CGPoint(x: 12, y: 2) : CGPoint(x: 2, y: 14)
                let b = vertical ? CGPoint(x: 12, y: 26) : CGPoint(x: 22, y: 14)
                p.move(to: a); p.addLine(to: b)
                Self.addArrowHead(p, at: a, toward: b)
                Self.addArrowHead(p, at: b, toward: a)
                if shape == 9 {
                    p.move(to: CGPoint(x: 2, y: 14)); p.addLine(to: CGPoint(x: 22, y: 14))
                    p.move(to: CGPoint(x: 12, y: 2)); p.addLine(to: CGPoint(x: 12, y: 26))
                    Self.addArrowHead(p, at: CGPoint(x: 12, y: 2), toward: CGPoint(x: 12, y: 26))
                    Self.addArrowHead(p, at: CGPoint(x: 12, y: 26), toward: CGPoint(x: 12, y: 2))
                }
            }
            return (p, CGPoint(x: 12, y: 14))
        case 10: // Not-allowed.
            p.append(UIBezierPath(ovalIn: CGRect(x: 2, y: 2, width: 20, height: 20)))
            p.move(to: CGPoint(x: 5, y: 21)); p.addLine(to: CGPoint(x: 21, y: 5))
            return (p, CGPoint(x: 12, y: 12))
        default:
            return (nil, .zero)
        }
    }

    private static func addArrowHead(_ path: UIBezierPath, at point: CGPoint, toward other: CGPoint) {
        let angle = atan2(other.y - point.y, other.x - point.x)
        let length: CGFloat = 6
        path.move(to: point)
        path.addLine(to: CGPoint(x: point.x + cos(angle + .pi / 6) * length,
                                 y: point.y + sin(angle + .pi / 6) * length))
        path.move(to: point)
        path.addLine(to: CGPoint(x: point.x + cos(angle - .pi / 6) * length,
                                 y: point.y + sin(angle - .pi / 6) * length))
    }

    private static func hasOpenStroke(_ shape: UInt8) -> Bool {
        shape == 2 || shape == 4 || (5...10).contains(shape)
    }
}
