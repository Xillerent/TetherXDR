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
    private var selectedButtonID: UUID?
    private var keyOpacity: CGFloat { editing ? 1 : CGFloat(layout.buttonOpacity) }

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
        let updated = layout.sanitized
        if self.chinese == chinese, self.layout.isEnabled == updated.isEnabled,
           self.layout.buttons == updated.buttons, self.layout.buttonOpacity != updated.buttonOpacity {
            self.layout = updated
            for view in keyViews.values { view.alpha = keyOpacity }
            return
        }
        releaseAll()
        self.layout = updated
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
        for view in keyViews.values {
            view.isEditing = editing
            view.alpha = keyOpacity
        }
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
        for button in layout.buttons where !button.isHidden {
            guard let view = keyViews[button.id] else { continue }
            let size = renderedSize(for: button, in: area)
            let width = min(area.width, size * CGFloat(button.widthScale))
            let height = min(area.height, size * CGFloat(button.heightScale))
            let x = area.minX + CGFloat(button.x) * max(0, area.width - width)
            let y = area.minY + CGFloat(button.y) * max(0, area.height - height)
            view.frame = CGRect(x: x, y: y, width: width, height: height)
            view.cornerRadius = CGFloat(button.cornerRadius)
            view.isSelected = editing && selectedButtonID == button.id
        }
        // If rotation or a size class change shrinks the safe area, persist clamped
        // normalized coordinates so the keys remain reachable after relayout.
        var changed = false
        for index in layout.buttons.indices where !layout.buttons[index].isHidden {
            let size = renderedSize(for: layout.buttons[index], in: area)
            let width = min(area.width, size * CGFloat(layout.buttons[index].widthScale))
            let height = min(area.height, size * CGFloat(layout.buttons[index].heightScale))
            let maxX = max(0, area.width - width)
            let maxY = max(0, area.height - height)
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
        for view in subviews.reversed() where view.point(inside: convert(point, to: view), with: event) {
            return view
        }
        return nil
    }

    private func renderedSize(for button: VirtualKeyboardButton, in area: CGRect) -> CGFloat {
        let minimum = CGFloat(VirtualKeyboardButtonMetrics.sizeRange.lowerBound)
        return min(max(minimum, CGFloat(button.size)), CGFloat(VirtualKeyboardButtonMetrics.sizeRange.upperBound))
    }

    private func rebuildKeys() {
        for view in keyViews.values { view.removeFromSuperview() }
        keyViews.removeAll()
        guard layout.isEnabled else { return }
        for button in layout.buttons where !button.isHidden {
            let view = FloatingKeyboardKeyView()
            view.alpha = keyOpacity
            view.keyTitle = button.title(chinese: chinese)
            view.accessibilityLabel = button.title(chinese: chinese)
            view.accessibilityValue = editing && selectedButtonID == button.id
                ? (chinese ? "圆角 \(Int(button.cornerRadius)) 点" : "Corner radius \(Int(button.cornerRadius)) points")
                : nil
            view.accessibilityTraits = .keyboardKey
            view.isEditing = editing
            view.isSelected = editing && selectedButtonID == button.id
            if editing && selectedButtonID == button.id {
                view.accessibilityValue = chinese ? "圆角 \(Int(button.cornerRadius)) 点" : "Corner radius \(Int(button.cornerRadius)) points"
            } else { view.accessibilityValue = nil }
            view.onTouchBegan = { [weak self] touch in self?.begin(touch, buttonID: button.id) }
            view.onTouchEnded = { [weak self] touch in self?.end(touch) }
            view.onMove = { [weak self] touch, delta in self?.move(touch, buttonID: button.id, delta: delta) }
            view.onSelect = { [weak self] in self?.select(button.id) }
            view.onResize = { [weak self] delta, corner in self?.resize(buttonID: button.id, delta: delta, corner: corner) }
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
        selectedButtonID = buttonID
        let area = safeAreaLayoutGuide.layoutFrame
        let size = renderedSize(for: layout.buttons[index], in: area)
        let travelX = max(0, area.width - min(area.width, size * CGFloat(layout.buttons[index].widthScale)))
        let travelY = max(0, area.height - min(area.height, size * CGFloat(layout.buttons[index].heightScale)))
        if travelX > 0 { layout.buttons[index].x = min(max(layout.buttons[index].x + Double(delta.x / travelX), 0), 1) }
        if travelY > 0 { layout.buttons[index].y = min(max(layout.buttons[index].y + Double(delta.y / travelY), 0), 1) }
        layoutSubviews()
        layout.save()
        onLayoutChanged?(layout)
    }

    private func notifyKeys() { onKeysChanged?(usageOrder) }

    private func resize(buttonID: UUID, delta: CGPoint, corner: FloatingKeyboardKeyView.Handle) {
        guard editing, let index = layout.buttons.firstIndex(where: { $0.id == buttonID }),
              delta.x.isFinite, delta.y.isFinite else { return }
        selectedButtonID = buttonID
        let old = layout.buttons[index]
        let area = safeAreaLayoutGuide.layoutFrame
        let base = renderedSize(for: old, in: area)
        let oldWidth = min(area.width, base * CGFloat(old.widthScale))
        let oldHeight = min(area.height, base * CGFloat(old.heightScale))
        let oldOriginX = CGFloat(old.x) * max(0, area.width - oldWidth)
        let oldOriginY = CGFloat(old.y) * max(0, area.height - oldHeight)
        let xSign: CGFloat = (corner == .topLeft || corner == .bottomLeft) ? -1 : 1
        let ySign: CGFloat = (corner == .topLeft || corner == .topRight) ? -1 : 1
        let scaleLimits = VirtualKeyboardButtonMetrics.transformScaleRange
        let minWidth = max(1, base * CGFloat(scaleLimits.lowerBound))
        let maxWidth = max(minWidth, min(area.width, base * CGFloat(scaleLimits.upperBound)))
        let minHeight = max(1, base * CGFloat(scaleLimits.lowerBound))
        let maxHeight = max(minHeight, min(area.height, base * CGFloat(scaleLimits.upperBound)))
        let proposedWidth = min(max(base * CGFloat(old.widthScale) + delta.x * xSign, minWidth), maxWidth)
        let proposedHeight = min(max(base * CGFloat(old.heightScale) + delta.y * ySign, minHeight), maxHeight)
        let leftHandle = corner == .topLeft || corner == .bottomLeft
        let topHandle = corner == .topLeft || corner == .topRight
        let fixedRight = oldOriginX + oldWidth
        let fixedBottom = oldOriginY + oldHeight
        let width = min(proposedWidth, leftHandle ? fixedRight : max(1, area.width - oldOriginX))
        let height = min(proposedHeight, topHandle ? fixedBottom : max(1, area.height - oldOriginY))
        let newWidth = max(1, width)
        let newHeight = max(1, height)
        layout.buttons[index].widthScale = min(max(Double(newWidth / base), scaleLimits.lowerBound), scaleLimits.upperBound)
        layout.buttons[index].heightScale = min(max(Double(newHeight / base), scaleLimits.lowerBound), scaleLimits.upperBound)
        let originX = leftHandle ? fixedRight - newWidth : oldOriginX
        let originY = topHandle ? fixedBottom - newHeight : oldOriginY
        let travelX = max(0, area.width - newWidth)
        let travelY = max(0, area.height - newHeight)
        layout.buttons[index].x = travelX > 0 ? min(max(Double(originX / travelX), 0), 1) : 0
        layout.buttons[index].y = travelY > 0 ? min(max(Double(originY / travelY), 0), 1) : 0
        setNeedsLayout()
        layoutSubviews()
        layout.save()
        onLayoutChanged?(layout)
    }

    private func select(_ buttonID: UUID) {
        guard editing else { return }
        selectedButtonID = buttonID
        setNeedsLayout()
        layoutSubviews()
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
    enum Handle: Equatable { case topLeft, topRight, bottomLeft, bottomRight }
    var onTouchBegan: ((UITouch) -> Void)?
    var onTouchEnded: ((UITouch) -> Void)?
    var onMove: ((UITouch, CGPoint) -> Void)?
    var onSelect: (() -> Void)?
    var onAccessibilityActivate: (() -> Bool)?
    var isEditing = false { didSet { updateAppearance() } }
    var isPressed = false { didSet { updateAppearance() } }
    var isSelected = false { didSet { updateAppearance(); setNeedsLayout() } }
    var cornerRadius: CGFloat = 14 { didSet { layer.cornerRadius = min(cornerRadius, min(bounds.width, bounds.height) / 2) } }
    var keyTitle = "" { didSet { titleLabel.text = keyTitle } }
    private let fillView = UIView()
    private let titleLabel = UILabel()
    private var lastPoint: [ObjectIdentifier: CGPoint] = [:]
    private var resizeHandle: Handle?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        isAccessibilityElement = true
        isOpaque = false
        fillView.isUserInteractionEnabled = false
        fillView.layer.cornerCurve = .continuous
        fillView.layer.borderWidth = 1
        fillView.clipsToBounds = true
        addSubview(fillView)
        titleLabel.font = .systemFont(ofSize: 17, weight: .semibold)
        titleLabel.textAlignment = .center
        titleLabel.adjustsFontSizeToFitWidth = true
        titleLabel.minimumScaleFactor = 0.65
        titleLabel.isUserInteractionEnabled = false
        fillView.addSubview(titleLabel)
        updateAppearance()
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override func layoutSubviews() {
        super.layoutSubviews()
        layer.cornerRadius = min(cornerRadius, min(bounds.width, bounds.height) / 2)
        fillView.frame = bounds
        fillView.layer.cornerRadius = layer.cornerRadius
        titleLabel.frame = bounds.insetBy(dx: 8, dy: 6)
        layer.shadowPath = UIBezierPath(roundedRect: bounds, cornerRadius: layer.cornerRadius).cgPath
    }
    override func accessibilityActivate() -> Bool { onAccessibilityActivate?() ?? false }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        if isEditing && isSelected {
            let reach: CGFloat = 16
            if [CGPoint.zero, CGPoint(x: bounds.maxX, y: 0), CGPoint(x: 0, y: bounds.maxY), CGPoint(x: bounds.maxX, y: bounds.maxY)]
                .contains(where: { hypot($0.x - point.x, $0.y - point.y) <= reach }) { return true }
        }
        return UIBezierPath(roundedRect: bounds, cornerRadius: min(cornerRadius, min(bounds.width, bounds.height) / 2)).contains(point)
    }

    func resetTouchState() {
        lastPoint.removeAll()
        resizeHandle = nil
        isPressed = false
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches where touch.type == .direct {
            let id = ObjectIdentifier(touch)
            lastPoint[id] = touch.location(in: superview)
            onTouchBegan?(touch)
        }
        if isEditing {
            onSelect?()
            if isSelected { resizeHandle = handle(at: touches.first?.location(in: self) ?? .zero) }
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches where touch.type == .direct {
            let id = ObjectIdentifier(touch)
            let point = touch.location(in: superview)
            let previous = lastPoint[id] ?? point
            lastPoint[id] = point
            if isEditing, let handle = resizeHandle {
                onResize?(CGPoint(x: point.x - previous.x, y: point.y - previous.y), handle)
            } else {
                onMove?(touch, CGPoint(x: point.x - previous.x, y: point.y - previous.y))
            }
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches { lastPoint.removeValue(forKey: ObjectIdentifier(touch)); onTouchEnded?(touch) }
        if lastPoint.isEmpty { resizeHandle = nil }
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { touchesEnded(touches, with: event) }

    var onResize: ((CGPoint, Handle) -> Void)?

    private func handle(at point: CGPoint) -> Handle? {
        let radius: CGFloat = 24
        let corners: [(Handle, CGPoint)] = [(.topLeft, .zero), (.topRight, CGPoint(x: bounds.maxX, y: 0)),
                                             (.bottomLeft, CGPoint(x: 0, y: bounds.maxY)), (.bottomRight, CGPoint(x: bounds.maxX, y: bounds.maxY))]
        return corners.first { hypot($0.1.x - point.x, $0.1.y - point.y) <= radius }?.0
    }

    override func draw(_ rect: CGRect) {
        guard isEditing && isSelected, let context = UIGraphicsGetCurrentContext() else { return }
        context.setShadow(offset: CGSize(width: 0, height: 1), blur: 3, color: UIColor.black.withAlphaComponent(0.6).cgColor)
        for point in [CGPoint.zero, CGPoint(x: bounds.maxX, y: 0), CGPoint(x: 0, y: bounds.maxY), CGPoint(x: bounds.maxX, y: bounds.maxY)] {
            let handle = CGRect(x: point.x - 9, y: point.y - 9, width: 18, height: 18)
            context.setFillColor(UIColor.white.cgColor)
            context.fillEllipse(in: handle)
            context.setStrokeColor(UIColor.systemOrange.cgColor)
            context.setLineWidth(3)
            context.strokeEllipse(in: handle.insetBy(dx: 1.5, dy: 1.5))
        }
    }

    private func updateAppearance() {
        let dark = traitCollection.userInterfaceStyle == .dark
        fillView.backgroundColor = isEditing ? UIColor.systemOrange.withAlphaComponent(0.88)
            : (isPressed ? (dark ? .systemGray4 : .systemGray3) : (dark ? .secondarySystemBackground : .white))
        fillView.layer.borderColor = ((isEditing && isSelected) ? UIColor.systemOrange : UIColor.separator).cgColor
        layer.shadowColor = UIColor.black.cgColor
        layer.shadowOpacity = 0.2
        layer.shadowRadius = 5
        layer.shadowOffset = CGSize(width: 0, height: 2)
        titleLabel.textColor = (isEditing || isPressed) ? .white : (dark ? .label : .darkText)
        setNeedsDisplay()
    }

    override func traitCollectionDidChange(_ previousTraitCollection: UITraitCollection?) {
        super.traitCollectionDidChange(previousTraitCollection)
        if previousTraitCollection?.userInterfaceStyle != traitCollection.userInterfaceStyle { updateAppearance() }
    }
}
