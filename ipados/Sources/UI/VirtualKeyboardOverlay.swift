import UIKit

/// Pass-through floating HID keyboard. It owns touches only where a key is visible.
final class VirtualKeyboardOverlay: UIView {
    var onKeysChanged: (([UInt8]) -> Void)?
    var onLayoutChanged: ((VirtualKeyboardLayout) -> Void)?

    private var layout = VirtualKeyboardLayout.load()
    private var chinese = false
    private var inputEnabled = true
    private var editing = false
    override var isHidden: Bool {
        didSet { if isHidden { releaseAll() } }
    }
    private var keyViews: [UUID: FloatingKeyboardKeyView] = [:]
    private var touchOwners: [ObjectIdentifier: UUID] = [:]
    private var activeButtons: [UUID: Set<ObjectIdentifier>] = [:]
    private var usageCounts: [UInt8: Int] = [:]
    private var usageOrder: [UInt8] = []

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        isAccessibilityElement = false
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
    }

    func apply(layout: VirtualKeyboardLayout, chinese: Bool) {
        releaseAll()
        self.layout = layout
        self.chinese = chinese
        rebuildKeys()
        setNeedsLayout()
    }

    func setInputEnabled(_ enabled: Bool) {
        guard inputEnabled != enabled else { return }
        inputEnabled = enabled
        if !enabled { releaseAll() }
        accessibilityElementsHidden = !enabled && !editing
    }

    func setEditing(_ editing: Bool) {
        guard self.editing != editing else { return }
        releaseAll()
        self.editing = editing
        accessibilityElementsHidden = !inputEnabled && !editing
        for view in keyViews.values { view.isEditing = editing }
        setNeedsLayout()
    }

    func releaseAll() {
        guard !touchOwners.isEmpty || !usageOrder.isEmpty else { return }
        touchOwners.removeAll()
        activeButtons.removeAll()
        usageCounts.removeAll()
        usageOrder.removeAll()
        for view in keyViews.values { view.resetTouchState() }
        onKeysChanged?([])
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let area = safeAreaLayoutGuide.layoutFrame
        for button in layout.buttons {
            guard let view = keyViews[button.id] else { continue }
            let diameter = renderedSize(for: button, in: area)
            let x = area.minX + CGFloat(button.x) * max(0, area.width - diameter)
            let y = area.minY + CGFloat(button.y) * max(0, area.height - diameter)
            view.frame = CGRect(x: x, y: y, width: diameter, height: diameter)
        }
        // If rotation or a size class change shrinks the safe area, persist clamped
        // normalized coordinates so the keys remain reachable after relayout.
        var changed = false
        for index in layout.buttons.indices {
            let diameter = renderedSize(for: layout.buttons[index], in: area)
            let maxX = max(0, area.width - diameter)
            let maxY = max(0, area.height - diameter)
            let oldX = layout.buttons[index].x
            let oldY = layout.buttons[index].y
            layout.buttons[index].x = maxX > 0 ? min(max(oldX, 0), 1) : 0
            layout.buttons[index].y = maxY > 0 ? min(max(oldY, 0), 1) : 0
            changed = changed || oldX != layout.buttons[index].x || oldY != layout.buttons[index].y
        }
        if changed { layout.save(); onLayoutChanged?(layout) }
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window == nil { releaseAll() }
    }

    /// Returning nil outside key frames lets the display surface and its Pencil
    /// handling receive the same touch normally.
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        guard !isHidden, alpha > 0.01, isUserInteractionEnabled,
              layout.isEnabled, inputEnabled || editing else { return nil }
        if event?.allTouches?.contains(where: { touch in
            guard touch.type == .pencil else { return false }
            let pencilPoint = touch.location(in: self)
            return hypot(pencilPoint.x - point.x, pencilPoint.y - point.y) < 2
        }) == true { return nil }
        for view in subviews.reversed() where view.frame.contains(point) {
            return view
        }
        return nil
    }

    private func renderedSize(for button: VirtualKeyboardButton, in area: CGRect) -> CGFloat {
        let minimum = CGFloat(VirtualKeyboardButtonMetrics.sizeRange.lowerBound)
        return min(max(minimum, CGFloat(button.size)), max(minimum, min(area.width, area.height)))
    }

    private func rebuildKeys() {
        for view in keyViews.values { view.removeFromSuperview() }
        keyViews.removeAll()
        guard layout.isEnabled else { return }
        for button in layout.buttons {
            let view = FloatingKeyboardKeyView()
            view.keyTitle = button.title(chinese: chinese)
            view.accessibilityLabel = button.title(chinese: chinese)
            view.accessibilityTraits = .keyboardKey
            view.isEditing = editing
            view.onTouchBegan = { [weak self] touch in self?.begin(touch, buttonID: button.id) }
            view.onTouchEnded = { [weak self] touch in self?.end(touch) }
            view.onMove = { [weak self] touch, delta in self?.move(touch, buttonID: button.id, delta: delta) }
            view.onResize = { [weak self] factor in self?.resize(buttonID: button.id, factor: factor) }
            view.onAccessibilityActivate = { [weak self] in self?.activate(button) ?? false }
            keyViews[button.id] = view
            addSubview(view)
        }
    }

    private func begin(_ touch: UITouch, buttonID: UUID) {
        guard editing || inputEnabled, layout.isEnabled else { return }
        let owner = ObjectIdentifier(touch)
        guard touchOwners[owner] == nil else { return }
        touchOwners[owner] = buttonID
        if editing { return }
        let isFirstOwner = activeButtons[buttonID]?.isEmpty ?? true
        activeButtons[buttonID, default: []].insert(owner)
        if isFirstOwner, let model = layout.buttons.first(where: { $0.id == buttonID }) {
            keyViews[buttonID]?.isPressed = true
            for usage in model.usages {
                if usageCounts[usage] == nil { usageOrder.append(usage); usageCounts[usage] = 1 }
                else { usageCounts[usage, default: 0] += 1 }
            }
            notifyKeys()
        }
    }

    private func end(_ touch: UITouch) {
        let owner = ObjectIdentifier(touch)
        guard let buttonID = touchOwners.removeValue(forKey: owner) else { return }
        if editing { return }
        guard var owners = activeButtons[buttonID] else { return }
        owners.remove(owner)
        if owners.isEmpty {
            activeButtons.removeValue(forKey: buttonID)
            keyViews[buttonID]?.isPressed = false
            if let model = layout.buttons.first(where: { $0.id == buttonID }) {
                for usage in model.usages {
                    let remaining = (usageCounts[usage] ?? 1) - 1
                    if remaining <= 0 {
                        usageCounts.removeValue(forKey: usage)
                        usageOrder.removeAll { $0 == usage }
                    } else { usageCounts[usage] = remaining }
                }
                notifyKeys()
            }
        } else { activeButtons[buttonID] = owners }
    }

    private func move(_ touch: UITouch, buttonID: UUID, delta: CGPoint) {
        guard editing, touchOwners[ObjectIdentifier(touch)] == buttonID,
              let index = layout.buttons.firstIndex(where: { $0.id == buttonID }) else { return }
        let area = safeAreaLayoutGuide.layoutFrame
        let size = renderedSize(for: layout.buttons[index], in: area)
        let travelX = max(0, area.width - size)
        let travelY = max(0, area.height - size)
        if travelX > 0 { layout.buttons[index].x = min(max(layout.buttons[index].x + Double(delta.x / travelX), 0), 1) }
        if travelY > 0 { layout.buttons[index].y = min(max(layout.buttons[index].y + Double(delta.y / travelY), 0), 1) }
        layoutSubviews()
        layout.save()
        onLayoutChanged?(layout)
    }

    private func notifyKeys() { onKeysChanged?(usageOrder) }

    private func resize(buttonID: UUID, factor: CGFloat) {
        guard editing, factor.isFinite, factor > 0.1,
              let index = layout.buttons.firstIndex(where: { $0.id == buttonID }) else { return }
        let sizes = VirtualKeyboardButtonMetrics.sizeRange
        layout.buttons[index].size = min(max(layout.buttons[index].size * Double(factor), sizes.lowerBound), sizes.upperBound)
        setNeedsLayout()
        layoutSubviews()
        layout.save()
        onLayoutChanged?(layout)
    }

    private func activate(_ button: VirtualKeyboardButton) -> Bool {
        guard inputEnabled, !editing else { return false }
        for usage in button.usages { usageCounts[usage, default: 0] += 1; if !usageOrder.contains(usage) { usageOrder.append(usage) } }
        notifyKeys()
        for usage in button.usages {
            usageCounts[usage, default: 1] -= 1
            if usageCounts[usage, default: 0] <= 0 { usageCounts.removeValue(forKey: usage); usageOrder.removeAll { $0 == usage } }
        }
        notifyKeys()
        return true
    }
}

private final class FloatingKeyboardKeyView: UIView {
    var onTouchBegan: ((UITouch) -> Void)?
    var onTouchEnded: ((UITouch) -> Void)?
    var onMove: ((UITouch, CGPoint) -> Void)?
    var onAccessibilityActivate: (() -> Bool)?
    var isEditing = false { didSet { updateAppearance() } }
    var isPressed = false { didSet { updateAppearance() } }
    var keyTitle = "" { didSet { titleLabel.text = keyTitle } }
    private let titleLabel = UILabel()
    private var lastPoint: [ObjectIdentifier: CGPoint] = [:]
    private var pinchDistance: CGFloat?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        isAccessibilityElement = true
        layer.cornerRadius = 14
        layer.cornerCurve = .continuous
        layer.borderWidth = 1
        titleLabel.font = .systemFont(ofSize: 17, weight: .semibold)
        titleLabel.textAlignment = .center
        titleLabel.adjustsFontSizeToFitWidth = true
        titleLabel.minimumScaleFactor = 0.65
        titleLabel.isUserInteractionEnabled = false
        addSubview(titleLabel)
        updateAppearance()
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override func layoutSubviews() { super.layoutSubviews(); titleLabel.frame = bounds.insetBy(dx: 4, dy: 3) }
    override func accessibilityActivate() -> Bool { onAccessibilityActivate?() ?? false }

    func resetTouchState() {
        lastPoint.removeAll()
        pinchDistance = nil
        isPressed = false
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches where touch.type == .direct {
            let id = ObjectIdentifier(touch)
            lastPoint[id] = touch.location(in: superview)
            onTouchBegan?(touch)
        }
        updatePinchBaseline()
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches where touch.type == .direct {
            let id = ObjectIdentifier(touch)
            let point = touch.location(in: superview)
            let previous = lastPoint[id] ?? point
            lastPoint[id] = point
            if isEditing, lastPoint.count > 1 {
                let current = directTouchPoints()
                if current.count >= 2, let first = current.first, let second = current.dropFirst().first {
                    let distance = hypot(first.x - second.x, first.y - second.y)
                    if let old = pinchDistance, old > 0 {
                        let factor = distance / old
                        onResize?(factor)
                    }
                    pinchDistance = distance
                }
            } else {
                onMove?(touch, CGPoint(x: point.x - previous.x, y: point.y - previous.y))
            }
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches { lastPoint.removeValue(forKey: ObjectIdentifier(touch)); onTouchEnded?(touch) }
        updatePinchBaseline()
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { touchesEnded(touches, with: event) }

    var onResize: ((CGFloat) -> Void)?

    private func directTouchPoints() -> [CGPoint] {
        // UIKit does not expose the current touch set here; the active points are
        // tracked independently so a second edit finger can resize the key.
        Array(lastPoint.values)
    }

    private func updatePinchBaseline() {
        let points = directTouchPoints()
        if points.count >= 2, let first = points.first, let second = points.dropFirst().first {
            pinchDistance = hypot(first.x - second.x, first.y - second.y)
        } else { pinchDistance = nil }
    }

    private func updateAppearance() {
        backgroundColor = isEditing ? UIColor.systemOrange.withAlphaComponent(0.88)
            : UIColor.secondarySystemBackground.withAlphaComponent(isPressed ? 1 : 0.94)
        layer.borderColor = (isEditing ? UIColor.systemOrange : UIColor.separator).cgColor
        layer.shadowColor = UIColor.black.cgColor
        layer.shadowOpacity = 0.2
        layer.shadowRadius = 5
        layer.shadowOffset = CGSize(width: 0, height: 2)
        titleLabel.textColor = isEditing ? .white : .label
    }
}
