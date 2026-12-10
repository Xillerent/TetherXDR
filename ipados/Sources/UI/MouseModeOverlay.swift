import UIKit

final class MouseModeOverlay: UIView {
    var onButtonsChanged: ((UInt8) -> Void)?
    var onWheel: ((Int16) -> Void)?

    private let panel = GlassSurfaceView(radius: 18)
    private let buttons = [MouseButton(type: .system), MouseButton(type: .system), MouseButton(type: .system)]
    private let wheelLabel = UILabel()
    private let wheel = MouseWheelSlider()
    private var held: UInt8 = 0

    override init(frame: CGRect) {
        super.init(frame: frame)
        isHidden = true
        accessibilityIdentifier = "mouseModeControls"
        panel.translatesAutoresizingMaskIntoConstraints = false
        panel.isUserInteractionEnabled = false
        addSubview(panel)

        for (button, mask) in zip(buttons, [1, 2, 4]) {
            button.tag = mask
            button.addTarget(self, action: #selector(buttonDown(_:)), for: [.touchDown, .touchDragEnter])
            button.addTarget(self, action: #selector(buttonUp(_:)),
                             for: [.touchUpInside, .touchUpOutside, .touchDragExit, .touchCancel])
            button.accessibilityClick = { [weak self, weak button] in
                guard let self, let button else { return }
                self.buttonDown(button)
                self.buttonUp(button)
            }
            button.heightAnchor.constraint(equalToConstant: 42).isActive = true
        }
        wheelLabel.font = .preferredFont(forTextStyle: .caption2)
        wheelLabel.textAlignment = .center
        wheelLabel.isAccessibilityElement = false
        wheel.onWheel = { [weak self] delta in self?.onWheel?(delta) }
        wheel.heightAnchor.constraint(equalToConstant: 88).isActive = true

        let stack = UIStackView(arrangedSubviews: buttons.map { $0 as UIView } + [wheelLabel, wheel])
        stack.axis = .vertical
        stack.spacing = 4
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            panel.topAnchor.constraint(equalTo: topAnchor),
            panel.bottomAnchor.constraint(equalTo: bottomAnchor),
            panel.leadingAnchor.constraint(equalTo: leadingAnchor),
            panel.trailingAnchor.constraint(equalTo: trailingAnchor),
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 7),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -7),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 6),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -6)
        ])
        localize(chinese: true)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    func localize(chinese: Bool) {
        let titles = chinese ? ["左键", "右键", "中键"] : ["Left", "Right", "Middle"]
        let voiceOver = chinese ? ["鼠标左键", "鼠标右键", "鼠标中键"] : ["Left mouse button", "Right mouse button", "Middle mouse button"]
        for (index, button) in buttons.enumerated() {
            var config = UIButton.Configuration.gray()
            config.title = titles[index]
            config.cornerStyle = .medium
            config.contentInsets = NSDirectionalEdgeInsets(top: 3, leading: 1, bottom: 3, trailing: 1)
            config.titleTextAttributesTransformer = UIConfigurationTextAttributesTransformer { attributes in
                var result = attributes
                result.font = .systemFont(ofSize: 13, weight: .semibold)
                return result
            }
            button.configuration = config
            button.accessibilityLabel = voiceOver[index]
        }
        wheelLabel.text = chinese ? "滚轮" : "Wheel"
        wheel.accessibilityLabel = chinese ? "鼠标滚轮" : "Mouse wheel"
        wheel.accessibilityHint = chinese ? "向上或向下滑动滚动" : "Slide up or down to scroll"
    }

    func applyAppearance(transparency: Float?, liveMaterial: Bool) {
        panel.applyAppearance(transparency: transparency, liveMaterial: liveMaterial)
    }

    func releaseAll() {
        wheel.reset()
        changeButtons(to: 0)
    }

    @objc private func buttonDown(_ sender: UIButton) { changeButtons(to: held | UInt8(sender.tag)) }
    @objc private func buttonUp(_ sender: UIButton) { changeButtons(to: held & ~UInt8(sender.tag)) }

    private func changeButtons(to next: UInt8) {
        guard held != next else { return }
        held = next
        onButtonsChanged?(next)
    }
}

private final class MouseButton: UIButton {
    var accessibilityClick: (() -> Void)?

    override func accessibilityActivate() -> Bool {
        guard isEnabled, let accessibilityClick else { return false }
        accessibilityClick()
        return true
    }
}

private final class MouseWheelSlider: UIControl {
    var onWheel: ((Int16) -> Void)?
    private let track = UIView()
    private let thumb = UIView()
    private var previousY: CGFloat?
    private var remaining: CGFloat = 0
    private let pointsPerNotch: CGFloat = 12

    override init(frame: CGRect) {
        super.init(frame: frame)
        isAccessibilityElement = true
        accessibilityTraits = .adjustable
        track.backgroundColor = .tertiaryLabel
        track.layer.cornerRadius = 2
        thumb.backgroundColor = .label
        thumb.layer.cornerRadius = 4
        for part in [track, thumb] {
            part.isUserInteractionEnabled = false
            addSubview(part)
        }
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func layoutSubviews() {
        super.layoutSubviews()
        track.frame = CGRect(x: bounds.midX - 2, y: 4, width: 4, height: bounds.height - 8)
        let y = min(max(previousY ?? bounds.midY, 12), bounds.height - 12)
        thumb.frame = CGRect(x: bounds.midX - 10, y: y - 8, width: 20, height: 16)
    }

    override func beginTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        previousY = touch.location(in: self).y
        remaining = 0
        setNeedsLayout()
        return true
    }

    override func continueTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        let y = touch.location(in: self).y
        if let previousY { remaining += previousY - y }
        previousY = y
        let notches = Int(remaining / pointsPerNotch)
        if notches != 0 {
            remaining -= CGFloat(notches) * pointsPerNotch
            onWheel?(Int16(clamping: notches * 120))
        }
        setNeedsLayout()
        return true
    }

    override func endTracking(_ touch: UITouch?, with event: UIEvent?) { reset() }
    override func cancelTracking(with event: UIEvent?) { reset() }
    override func accessibilityIncrement() { onWheel?(120) }
    override func accessibilityDecrement() { onWheel?(-120) }

    func reset() {
        previousY = nil
        remaining = 0
        setNeedsLayout()
    }
}
