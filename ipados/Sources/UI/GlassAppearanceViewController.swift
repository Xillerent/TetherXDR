import UIKit

final class GlassAppearanceViewController: UIViewController {
    private let isChinese: Bool
    private let systemSwitch = UISwitch()
    private let slider = UISlider()
    private let valueLabel = UILabel()
    private let onChange: (Bool, Float) -> Void

    init(isChinese: Bool, followsSystem: Bool, transparency: Float, onChange: @escaping (Bool, Float) -> Void) {
        self.isChinese = isChinese
        self.onChange = onChange
        super.init(nibName: nil, bundle: nil)
        systemSwitch.isOn = followsSystem
        slider.value = transparency
        modalPresentationStyle = .popover
    }

    required init?(coder: NSCoder) { fatalError("GlassAppearanceViewController uses programmatic layout") }

    override func viewDidLoad() {
        super.viewDidLoad()
        let titleLabel = UILabel()
        titleLabel.text = "Liquid Glass"
        titleLabel.font = .preferredFont(forTextStyle: .title2)
        titleLabel.accessibilityTraits = .header

        let systemLabel = UILabel()
        systemLabel.text = isChinese ? "跟随系统" : "Follow System"
        systemLabel.isAccessibilityElement = false
        systemSwitch.accessibilityLabel = systemLabel.text

        let sliderLabel = UILabel()
        sliderLabel.text = isChinese ? "玻璃透明度" : "Glass Transparency"
        sliderLabel.isAccessibilityElement = false
        slider.accessibilityLabel = sliderLabel.text
        slider.minimumValueImage = UIImage(systemName: "circle.lefthalf.filled")
        slider.maximumValueImage = UIImage(systemName: "circle")

        valueLabel.font = .monospacedDigitSystemFont(ofSize: 15, weight: .medium)
        valueLabel.isAccessibilityElement = false
        let levels = UIStackView(arrangedSubviews: [sliderLabel, valueLabel])
        levels.distribution = .equalSpacing
        let systemRow = UIStackView(arrangedSubviews: [systemLabel, systemSwitch])
        systemRow.alignment = .center
        systemRow.distribution = .equalSpacing

        var doneStyle = UIButton.Configuration.tinted()
        doneStyle.title = isChinese ? "完成" : "Done"
        let done = UIButton(configuration: doneStyle, primaryAction: UIAction { [weak self] _ in
            self?.dismiss(animated: true)
        })
        let stack = UIStackView(arrangedSubviews: [titleLabel, systemRow, levels, slider, done])
        stack.axis = .vertical
        stack.spacing = 14
        stack.setCustomSpacing(4, after: levels)
        stack.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(stack)
        let guide = view.layoutMarginsGuide
        view.directionalLayoutMargins = NSDirectionalEdgeInsets(top: 20, leading: 20, bottom: 20, trailing: 20)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: guide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: guide.trailingAnchor),
            stack.topAnchor.constraint(equalTo: guide.topAnchor),
            stack.bottomAnchor.constraint(equalTo: guide.bottomAnchor)
        ])
        let width: CGFloat = 340
        let height = stack.systemLayoutSizeFitting(
            CGSize(width: width - 40, height: UIView.layoutFittingCompressedSize.height),
            withHorizontalFittingPriority: .required, verticalFittingPriority: .fittingSizeLevel
        ).height + 40
        preferredContentSize = CGSize(width: width, height: ceil(height))
        systemSwitch.addTarget(self, action: #selector(updatePreference), for: .valueChanged)
        slider.addTarget(self, action: #selector(updatePreference), for: .valueChanged)
        refreshControls()
    }

    @objc private func updatePreference() {
        refreshControls()
        onChange(systemSwitch.isOn, slider.value)
    }

    private func refreshControls() {
        slider.isEnabled = !systemSwitch.isOn
        let percentage = slider.value.formatted(.percent.precision(.fractionLength(0)))
        valueLabel.text = systemSwitch.isOn ? (isChinese ? "系统" : "System") : percentage
        slider.accessibilityValue = valueLabel.text
    }
}
