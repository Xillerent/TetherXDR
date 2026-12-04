import UIKit

final class GlassSurfaceView: UIView {
    private let effectView = UIVisualEffectView()
    private let tintView = UIView()
    private var followsSystem: Bool?
    private var reducedTransparency: Bool?
    private var usesLiveMaterial: Bool?

    var contentView: UIView { effectView.contentView }

    init(radius: CGFloat, capsule: Bool = false) {
        super.init(frame: .zero)
        if #available(iOS 26.0, *) {
            effectView.cornerConfiguration = capsule ? .capsule() : .corners(radius: .fixed(radius))
        } else {
            effectView.layer.cornerRadius = radius
            effectView.layer.cornerCurve = .continuous
        }
        effectView.clipsToBounds = true
        effectView.frame = bounds
        effectView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        addSubview(effectView)
        tintView.isUserInteractionEnabled = false
        tintView.frame = contentView.bounds
        tintView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        contentView.addSubview(tintView)
    }

    required init?(coder: NSCoder) { fatalError("GlassSurfaceView uses programmatic layout") }

    /// Adjust only the tint layer. The system material and its content stay at full alpha.
    func applyAppearance(transparency: Float?, liveMaterial: Bool = true) {
        let usesSystem = transparency == nil
        let reduced = UIAccessibility.isReduceTransparencyEnabled
        if followsSystem != usesSystem || reducedTransparency != reduced || usesLiveMaterial != liveMaterial {
            followsSystem = usesSystem
            reducedTransparency = reduced
            usesLiveMaterial = liveMaterial
            if reduced || !liveMaterial {
                effectView.effect = nil
            } else if #available(iOS 26.0, *) {
                effectView.effect = UIGlassEffect(style: usesSystem ? .regular : .clear)
            } else {
                effectView.effect = UIBlurEffect(style: usesSystem ? .systemMaterial : .systemUltraThinMaterial)
            }
        }
        if reduced {
            tintView.backgroundColor = .secondarySystemBackground
        } else if !liveMaterial {
            let tint = 0.69 + 0.29 * CGFloat(1 - (transparency ?? 0.65))
            tintView.backgroundColor = UIColor.systemBackground.withAlphaComponent(tint)
        } else if let transparency {
            let tint = 0.12 + 0.78 * CGFloat(1 - transparency)
            tintView.backgroundColor = UIColor.systemBackground.withAlphaComponent(tint)
        } else {
            tintView.backgroundColor = .clear
        }
    }
}
