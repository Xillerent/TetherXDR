import UIKit

/// Full-display, touch-through overlay for mouse buttons and the wheel.
/// Only visible controls claim touches; the rest reach the streamed display.
final class MouseModeOverlay: UIView {
    var onButtonsChanged: ((UInt8) -> Void)?
    var onWheel: ((Int16) -> Void)?
    var onFinishEditing: (() -> Void)?

    private let panel = GlassSurfaceView(radius: 18)
    private let buttons = [MouseButton(type: .system), MouseButton(type: .system), MouseButton(type: .system)]
    private let wheelLabel = UILabel()
    private let wheel = MouseWheelSlider()
    private let editorBar = UIStackView()
    private let doneButton = UIButton(type: .system)
    private let resetButton = UIButton(type: .system)
    private var held: UInt8 = 0
    private var editing = false
    private var chinese = true
    private var settings = MouseModeSettings()
    private let buttonMasks: [UInt8] = [1, 2, 4]
    private let buttonKeys = ["mouseButtonLeftPosition", "mouseButtonRightPosition", "mouseButtonMiddlePosition"]
    private let defaults: [FloatingOverlayPosition] = [
        .init(x: 1, y: 0.40), .init(x: 1, y: 0.49), .init(x: 1, y: 0.58)
    ]
    private var positions: [FloatingOverlayPosition] = []
    private var hasSavedPosition: [Bool] = []
    private var dragStarts: [Int: (touch: ObjectIdentifier, point: CGPoint, position: FloatingOverlayPosition)] = [:]

    override var isHidden: Bool {
        didSet { if isHidden && !oldValue { releaseAll() } }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        isHidden = true
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        accessibilityIdentifier = "mouseModeControls"
        hasSavedPosition = buttonKeys.map { key in
            guard let values = UserDefaults.standard.array(forKey: "TetherXDR.\(key)") as? [Double],
                  values.count == 2 else { return false }
            return values.allSatisfy { $0.isFinite }
        }
        positions = zip(buttonKeys, defaults).map { FloatingOverlayPosition.load($0.0, fallback: $0.1) }

        panel.translatesAutoresizingMaskIntoConstraints = false
        panel.isUserInteractionEnabled = false
        addSubview(panel)

        for (index, button) in buttons.enumerated() {
            button.tag = index
            button.accessibilityIdentifier = ["mouseModeButton.left", "mouseModeButton.right", "mouseModeButton.middle"][index]
            button.addTarget(self, action: #selector(buttonDown(_:)), for: [.touchDown, .touchDragEnter])
            button.addTarget(self, action: #selector(buttonUp(_:)),
                             for: [.touchUpInside, .touchUpOutside, .touchDragExit, .touchCancel])
            button.accessibilityClick = { [weak self, weak button] in
                guard let self, let button, !self.editing else { return }
                self.buttonDown(button)
                self.buttonUp(button)
            }
            button.onEditTouch = { [weak self] button, touch, phase, point in
                self?.handleEditTouch(button, touch: touch, phase: phase, point: point)
            }
            addSubview(button)
        }

        wheelLabel.font = .preferredFont(forTextStyle: .caption2)
        wheelLabel.textAlignment = .center
        wheelLabel.isAccessibilityElement = false
        wheel.onWheel = { [weak self] delta in
            guard let self, !self.editing else { return }
            self.onWheel?(delta)
        }
        wheel.translatesAutoresizingMaskIntoConstraints = false
        wheel.accessibilityIdentifier = "mouseModeWheel"
        wheelLabel.translatesAutoresizingMaskIntoConstraints = false
        addSubview(wheelLabel)
        addSubview(wheel)

        configureEditorButton(doneButton)
        configureEditorButton(resetButton)
        doneButton.addTarget(self, action: #selector(finishEditing), for: .touchUpInside)
        resetButton.addTarget(self, action: #selector(resetTapped), for: .touchUpInside)
        doneButton.accessibilityIdentifier = "mouseModeEditor.done"
        resetButton.accessibilityIdentifier = "mouseModeEditor.reset"
        editorBar.axis = .horizontal
        editorBar.spacing = 8
        editorBar.distribution = .fillEqually
        editorBar.translatesAutoresizingMaskIntoConstraints = false
        editorBar.addArrangedSubview(doneButton)
        editorBar.addArrangedSubview(resetButton)
        editorBar.isHidden = true
        addSubview(editorBar)

        localize(chinese: true)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        guard !isHidden, isUserInteractionEnabled, alpha > 0.01 else { return false }
        if editing {
            return editorBar.convert(doneButton.frame, to: self).contains(point) ||
                editorBar.convert(resetButton.frame, to: self).contains(point) ||
                buttons.contains { $0.frame.contains(point) }
        }
        return buttons.contains { $0.frame.contains(point) } || wheel.frame.contains(point)
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let area = usableArea
        let buttonSizes = MouseModeSettings.Button.allCases.map { button in
            let scale = CGFloat(settings[button])
            return CGSize(width: min(76 * scale, area.width), height: min(42 * scale, area.height))
        }
        let wheelSize = CGSize(width: min(54, area.width), height: min(88, area.height))
        let buttonGap: CGFloat = 6
        let wheelLabelAndGap: CGFloat = 22
        let totalHeight = buttonSizes.reduce(0) { $0 + $1.height } +
            buttonGap * CGFloat(buttonSizes.count - 1) + wheelLabelAndGap + wheelSize.height
        var y = max(area.minY, area.midY - totalHeight / 2)
        for (index, button) in buttons.enumerated() {
            let buttonSize = buttonSizes[index]
            if dragStarts[index] == nil {
                if !hasSavedPosition[index] {
                    positions[index] = position(x: area.maxX - buttonSize.width, y: y, size: buttonSize, in: area)
                }
                button.frame = positions[index].frame(size: buttonSize, in: area)
            }
            y += buttonSize.height + buttonGap
        }

        let wheelY = min(area.maxY - wheelSize.height, y - buttonGap + wheelLabelAndGap)
        wheel.frame = CGRect(x: area.maxX - wheelSize.width, y: wheelY,
                             width: wheelSize.width, height: wheelSize.height)
        wheelLabel.frame = CGRect(x: wheel.frame.minX, y: wheel.frame.minY - 19,
                                  width: wheel.frame.width, height: 18)
        panel.frame = wheel.frame.insetBy(dx: -7, dy: -22)
        sendSubviewToBack(panel)

        let editorSize = CGSize(width: 190, height: 40)
        editorBar.frame = CGRect(x: area.midX - editorSize.width / 2,
                                 y: area.minY + 8, width: min(editorSize.width, area.width),
                                 height: editorSize.height)
    }

    func localize(chinese: Bool) {
        self.chinese = chinese
        let titles = chinese ? ["左键", "右键", "中键"] : ["Left", "Right", "Middle"]
        let voiceOver = chinese ? ["鼠标左键", "鼠标右键", "鼠标中键"] :
            ["Left mouse button", "Right mouse button", "Middle mouse button"]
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
            button.accessibilityHint = editing ?
                (chinese ? "拖动以重新放置" : "Drag to reposition") : nil
        }
        wheelLabel.text = chinese ? "滚轮" : "Wheel"
        wheel.accessibilityLabel = chinese ? "鼠标滚轮" : "Mouse wheel"
        wheel.accessibilityHint = chinese ? "向上或向下滑动滚动" : "Slide up or down to scroll"
        doneButton.setTitle(chinese ? "完成" : "Done", for: .normal)
        doneButton.accessibilityLabel = chinese ? "完成编辑" : "Done editing"
        resetButton.setTitle(chinese ? "重置" : "Reset", for: .normal)
        resetButton.accessibilityLabel = chinese ? "重置鼠标按钮位置" : "Reset mouse button positions"
    }

    func applyAppearance(transparency: Float?, liveMaterial: Bool) {
        panel.applyAppearance(transparency: transparency, liveMaterial: liveMaterial)
    }

    func applySettings(_ settings: MouseModeSettings) {
        self.settings = settings
        for control in buttons { control.alpha = CGFloat(settings.buttonOpacity) }
        setNeedsLayout()
    }

    func setEditing(_ enabled: Bool) {
        guard editing != enabled else { return }
        releaseAll()
        dragStarts.removeAll()
        editing = enabled
        editorBar.isHidden = !enabled
        wheel.isUserInteractionEnabled = !enabled
        wheel.accessibilityElementsHidden = enabled
        for button in buttons {
            button.isEditing = enabled
            button.layer.borderWidth = enabled ? 1 : 0
            button.layer.borderColor = enabled ? UIColor.white.withAlphaComponent(0.8).cgColor : nil
            button.accessibilityHint = enabled ? (chinese ? "拖动以重新放置" : "Drag to reposition") : nil
        }
        setNeedsLayout()
    }

    func releaseAll() {
        wheel.reset()
        changeButtons(to: 0)
        for (index, drag) in dragStarts { positions[index] = drag.position }
        dragStarts.removeAll()
        setNeedsLayout()
    }

    func resetButtonPositions() {
        dragStarts.removeAll()
        positions = defaults
        hasSavedPosition = Array(repeating: false, count: buttonKeys.count)
        for key in buttonKeys { UserDefaults.standard.removeObject(forKey: "TetherXDR.\(key)") }
        setNeedsLayout()
        layoutIfNeeded()
    }

    /// Test seam: apply a safe-area-clamped drag delta and persist the result.
    func moveButton(at index: Int, by offset: CGPoint) {
        guard positions.indices.contains(index) else { return }
        layoutIfNeeded()
        let area = usableArea
        let button = buttons[index]
        positions[index] = positions[index].moved(by: offset, size: button.bounds.size, in: area)
        positions[index].save(buttonKeys[index])
        hasSavedPosition[index] = true
        setNeedsLayout()
        layoutIfNeeded()
    }

    @objc private func finishEditing() { onFinishEditing?() }

    @objc private func resetTapped() { resetButtonPositions() }

    @objc private func buttonDown(_ sender: UIButton) {
        guard !editing, buttons.indices.contains(sender.tag) else { return }
        changeButtons(to: held | buttonMasks[sender.tag])
    }

    @objc private func buttonUp(_ sender: UIButton) {
        guard !editing, buttons.indices.contains(sender.tag) else { return }
        changeButtons(to: held & ~buttonMasks[sender.tag])
    }

    private func handleEditTouch(_ button: MouseButton, touch: UITouch, phase: MouseButton.EditPhase, point: CGPoint) {
        guard editing, let index = buttons.firstIndex(of: button) else { return }
        let identity = ObjectIdentifier(touch)
        switch phase {
        case .began:
            guard dragStarts[index] == nil else { return }
            dragStarts[index] = (identity, point, positions[index])
        case .moved:
            guard let drag = dragStarts[index], drag.touch == identity else { return }
            let area = usableArea
            let delta = CGPoint(x: point.x - drag.point.x, y: point.y - drag.point.y)
            positions[index] = drag.position.moved(by: delta, size: button.bounds.size, in: area)
            button.frame = positions[index].frame(size: button.bounds.size, in: area)
        case .ended:
            guard let drag = dragStarts.removeValue(forKey: index), drag.touch == identity else { return }
            positions[index].save(buttonKeys[index])
            hasSavedPosition[index] = true
        case .cancelled:
            guard let drag = dragStarts.removeValue(forKey: index), drag.touch == identity else { return }
            positions[index] = drag.position
            setNeedsLayout()
        }
    }

    private func configureEditorButton(_ button: UIButton) {
        var config = UIButton.Configuration.filled()
        config.cornerStyle = .medium
        config.contentInsets = NSDirectionalEdgeInsets(top: 6, leading: 14, bottom: 6, trailing: 14)
        button.configuration = config
        button.titleLabel?.font = .systemFont(ofSize: 14, weight: .semibold)
        button.accessibilityTraits = .button
    }

    private var usableArea: CGRect {
        let safeArea = safeAreaLayoutGuide.layoutFrame
        return safeArea.insetBy(dx: min(10, max(0, safeArea.width / 2)),
                                dy: min(10, max(0, safeArea.height / 2)))
    }

    private func position(x: CGFloat, y: CGFloat, size: CGSize, in area: CGRect) -> FloatingOverlayPosition {
        let travelX = max(0, area.width - size.width)
        let travelY = max(0, area.height - size.height)
        return FloatingOverlayPosition(x: travelX > 0 ? (x - area.minX) / travelX : 0,
                                       y: travelY > 0 ? (y - area.minY) / travelY : 0)
    }

    private func changeButtons(to next: UInt8) {
        guard held != next else { return }
        held = next
        onButtonsChanged?(next)
    }
}

private final class MouseButton: UIButton {
    enum EditPhase { case began, moved, ended, cancelled }
    var accessibilityClick: (() -> Void)?
    var onEditTouch: ((MouseButton, UITouch, EditPhase, CGPoint) -> Void)?
    var isEditing = false
    private var editTouch: UITouch?

    override func accessibilityActivate() -> Bool {
        guard isEnabled, let accessibilityClick else { return false }
        accessibilityClick()
        return true
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        if isEditing, editTouch == nil, let touch = touches.first {
            editTouch = touch
            onEditTouch?(self, touch, .began, touch.location(in: superview))
        }
        super.touchesBegan(touches, with: event)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if isEditing, let touch = editTouch, touches.contains(touch) {
            onEditTouch?(self, touch, .moved, touch.location(in: superview))
        }
        super.touchesMoved(touches, with: event)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        if isEditing, let touch = editTouch, touches.contains(touch) {
            onEditTouch?(self, touch, .ended, touch.location(in: superview))
            editTouch = nil
        }
        super.touchesEnded(touches, with: event)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        if isEditing, let touch = editTouch, touches.contains(touch) {
            onEditTouch?(self, touch, .cancelled, touch.location(in: superview))
            editTouch = nil
        }
        super.touchesCancelled(touches, with: event)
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
