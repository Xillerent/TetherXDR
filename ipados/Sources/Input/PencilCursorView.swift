import UIKit

/// Drawn above the streamed video, so Pencil movement is independent of the host frame rate.
final class PencilCursorView: UIView {
    var settings = PencilCursorSettings() {
        didSet {
            updateOutline()
            updatePosition()
        }
    }

    private let ring = CALayer()
    private let outerOutline = CAShapeLayer()
    private let innerOutline = CAShapeLayer()
    private var sample: (point: CGPoint, inContact: Bool)?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isUserInteractionEnabled = false
        isAccessibilityElement = false
        isOpaque = false
        backgroundColor = .clear
        clipsToBounds = true
        ring.bounds = CGRect(x: 0, y: 0, width: 16, height: 16)
        ring.isHidden = true
        layer.addSublayer(ring)

        let path = UIBezierPath(ovalIn: ring.bounds.insetBy(dx: 2, dy: 2)).cgPath
        for outline in [outerOutline, innerOutline] {
            outline.frame = ring.bounds
            outline.path = path
            outline.fillColor = UIColor.clear.cgColor
            ring.addSublayer(outline)
        }
        updateOutline()
    }

    required init?(coder: NSCoder) { fatalError("PencilCursorView uses programmatic layout") }

    override func layoutSubviews() {
        super.layoutSubviews()
        updatePosition()
    }

    func update(point: CGPoint, inContact: Bool, from sourceView: UIView) {
        sample = (sourceView.convert(point, to: self), inContact)
        updatePosition()
    }

    func reset() {
        sample = nil
        updatePosition()
    }

    private func updateOutline() {
        let automatic = settings.outline == .automatic
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        outerOutline.isHidden = !automatic
        outerOutline.strokeColor = UIColor.black.cgColor
        outerOutline.lineWidth = 3
        innerOutline.strokeColor = automatic ? UIColor.white.cgColor :
            UIColor(red: CGFloat(settings.red), green: CGFloat(settings.green), blue: CGFloat(settings.blue), alpha: 1).cgColor
        innerOutline.lineWidth = automatic ? 1.25 : 2
        CATransaction.commit()
    }

    private func updatePosition() {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        if let sample, bounds.contains(sample.point), settings.isVisible(inContact: sample.inContact) {
            ring.position = sample.point
            ring.isHidden = false
        } else {
            ring.isHidden = true
        }
        CATransaction.commit()
    }
}
