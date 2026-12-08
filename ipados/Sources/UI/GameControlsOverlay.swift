import UIKit

/// Touch samples come from the stationary overlay, not from the moving button.
final class GameControlsOverlay: UIView {
    enum TouchPhase { case began, moved, ended, cancelled }

    var onKeysChanged: (([UInt8]) -> Void)?
    var onMouseChanged: ((UInt8) -> Void)?
    var onLayoutChanged: ((GameMappingLayout) -> Void)?
    private(set) var layout = GameMappingLayout.defaults
    private var editing = false
    private var inputEnabled = false
    private var views: [String: GameControlView] = [:]
    private var keyState = GameMappingKeyState()
    private var mouseByTouch: [ObjectIdentifier: UInt8] = [:]
    private var active: [String: Set<ObjectIdentifier>] = [:]
    private var lastKeys: [UInt8] = []
    private var lastMask: UInt8 = 0

    private struct Drag {
        var owner: ObjectIdentifier
        var pickup: CGPoint
    }
    private var drags: [String: Drag] = [:]
    override init(frame: CGRect) { super.init(frame: frame); isMultipleTouchEnabled = true; backgroundColor = .clear }
    required init?(coder: NSCoder) { super.init(coder: coder); isMultipleTouchEnabled = true; backgroundColor = .clear }
    override var isHidden: Bool { didSet { if isHidden && !oldValue { releaseAll() } } }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        !isHidden && (inputEnabled || editing) && views.values.contains { view in
            (!editing || !view.isStick) && view.point(inside: convert(point, to: view), with: event)
        }
    }

    func apply(layout: GameMappingLayout, chinese: Bool) {
        releaseAll()
        drags.removeAll()
        self.layout = layout.sanitized
        views.values.forEach { $0.removeFromSuperview() }
        views.removeAll()
        for model in self.layout.controls {
            let control = GameControlView(frame: .zero)
            control.identifier = model.id
            control.isStick = model.kind == .stick
            control.titleLabel.text = control.isStick ? nil : model.label
            control.accessibilityLabel = control.isStick ? (chinese ? "移动摇杆" : "Movement stick") : model.label
            control.corner = CGFloat(model.cornerRadius)
            control.baseAlpha = CGFloat(model.opacity * self.layout.buttonOpacity)
            control.titleLabel.font = .systemFont(ofSize: max(14, CGFloat(model.size) * 0.26), weight: .semibold)
            control.isEditing = editing
            control.refreshStyle()
            control.onTouch = { [weak self] id, phase, point, owner in
                self?.handle(id, phase: phase, point: point, owner: owner)
            }
            views[model.id] = control
            addSubview(control)
        }
        setNeedsLayout()
    }

    func setInputEnabled(_ enabled: Bool) {
        guard enabled != inputEnabled else { return }
        inputEnabled = enabled
        if !enabled { releaseAll() }
    }
    func setEditing(_ enabled: Bool) {
        guard enabled != editing else { return }
        if !enabled {
            drags.removeAll()
            setNeedsLayout()
        }
        releaseAll()
        editing = enabled
        views.values.forEach { $0.isEditing = enabled }
    }
    func releaseAll() {
        keyState.clear(); mouseByTouch.removeAll(); active.removeAll()
        views.values.forEach { $0.isPressed = false; $0.stickVector = .zero }
        publish()
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        for model in layout.controls {
            guard drags[model.id] == nil, let control = views[model.id] else { continue }
            let s = min(CGFloat(model.size), min(bounds.width, bounds.height))
            control.frame = CGRect(x: CGFloat(model.x) * max(0, bounds.width-s),
                                   y: CGFloat(model.y) * max(0, bounds.height-s), width: s, height: s)
        }
    }
    func handle(_ id: String, phase: TouchPhase, point: CGPoint, owner: ObjectIdentifier) {
        guard let control = views[id], let index = layout.controls.firstIndex(where: { $0.id == id }) else { return }
        let model = layout.controls[index]
        if editing {
            guard !control.isStick else { return }
            switch phase {
            case .began:
                guard drags[id] == nil else { return }
                drags[id] = Drag(owner: owner, pickup: CGPoint(x: point.x - control.frame.minX, y: point.y - control.frame.minY))
            case .moved, .ended, .cancelled:
                guard let drag = drags[id], drag.owner == owner else { return }
                if phase == .cancelled {
                    drags.removeValue(forKey: id)
                    setNeedsLayout()
                    return
                }
                let width = max(0, bounds.width - control.bounds.width)
                let height = max(0, bounds.height - control.bounds.height)
                let origin = CGPoint(x: min(width, max(0, point.x - drag.pickup.x)),
                                     y: min(height, max(0, point.y - drag.pickup.y)))
                // Keep the preview in the view until this finger releases it.
                control.frame.origin = origin
                if phase == .ended {
                    if width > 0 { layout.controls[index].x = Double(origin.x / width) }
                    if height > 0 { layout.controls[index].y = Double(origin.y / height) }
                    drags.removeValue(forKey: id)
                    onLayoutChanged?(layout)
                }
            }
            return
        }

        guard inputEnabled else { return }
        let token = String(describing: owner)
        switch phase {
        case .began, .moved:
            if phase == .began {
                if control.isStick && !(active[id]?.isEmpty ?? true) { return }
                active[id, default: []].insert(owner)
            }
            guard active[id]?.contains(owner) == true else { return }
            switch model.kind {
            case .stick:
                let local = convert(point, to: control)
                let r = max(1, min(control.bounds.width, control.bounds.height) / 2)
                let dx = (local.x - control.bounds.midX) / r, dy = (local.y - control.bounds.midY) / r
                let length = max(1, hypot(dx, dy))
                control.stickVector = CGPoint(x: dx/length, y: dy/length)
                let directions = GameMappingLayout.directionBindings(dx: Double(dx), dy: Double(dy),
                                                                     mappings: layout.movementUsages)
                keyState.update(directions.filter { GameMappingLayout.directionMouse($0) == nil }, for: token)
                let directionMouseMask = directions.compactMap { GameMappingLayout.directionMouse($0) }
                    .reduce(UInt8(0)) { $0 | GameMappingControl.Kind.mouse($1).mouseMask }
                if directionMouseMask == 0 { mouseByTouch.removeValue(forKey: owner) }
                else { mouseByTouch[owner] = directionMouseMask }
            case let .key(keys): keyState.update(keys, for: token)
            case .mouse: mouseByTouch[owner] = model.kind.mouseMask
            }
            control.isPressed = true
        case .ended, .cancelled:
            guard active[id]?.remove(owner) != nil else { return }
            keyState.release(token)
            mouseByTouch.removeValue(forKey: owner)
            if active[id]?.isEmpty == true {
                active.removeValue(forKey: id)
                control.isPressed = false; control.stickVector = .zero
            }
        }
        publish()
    }

    private func publish() {
        let keys = keyState.usages, mask = mouseByTouch.values.reduce(UInt8(0)) { $0 | $1 }
        if keys != lastKeys { lastKeys = keys; onKeysChanged?(keys) }
        if mask != lastMask { lastMask = mask; onMouseChanged?(mask) }
    }
}

private final class GameControlView: UIView {
    var identifier = ""
    var isStick = false
    var isEditing = false { didSet { if oldValue != isEditing { refreshStyle() } } }
    var isPressed = false { didSet { if oldValue != isPressed { refreshStyle() } } }
    var corner: CGFloat = 16
    var baseAlpha: CGFloat = 1
    var stickVector: CGPoint = .zero { didSet { if oldValue != stickVector && isStick { setNeedsDisplay() } } }
    var onTouch: ((String, GameControlsOverlay.TouchPhase, CGPoint, ObjectIdentifier) -> Void)?
    let titleLabel = UILabel()

    override init(frame: CGRect) { super.init(frame: frame); configure() }
    required init?(coder: NSCoder) { super.init(coder: coder); configure() }
    private func configure() {
        isMultipleTouchEnabled = true; isOpaque = false; contentMode = .redraw
        titleLabel.isUserInteractionEnabled = false
        titleLabel.textAlignment = .center; titleLabel.textColor = .white
        titleLabel.adjustsFontSizeToFitWidth = true; titleLabel.minimumScaleFactor = 0.5
        addSubview(titleLabel)
        isAccessibilityElement = true; accessibilityTraits = .button
    }
    func refreshStyle() {
        alpha = isEditing ? 1 : baseAlpha
        backgroundColor = isStick ? .clear : (isPressed ? UIColor.systemBlue.withAlphaComponent(0.9) : UIColor(white: 0.12, alpha: 0.82))
        layer.borderWidth = isStick ? 0 : (isEditing ? 2 : 1)
        layer.borderColor = ((isEditing && !isStick) ? UIColor.systemCyan : UIColor.white.withAlphaComponent(0.74)).cgColor
        layer.masksToBounds = !isStick
        layer.cornerRadius = isStick ? 0 : min(corner, bounds.width/2)
        setNeedsDisplay()
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        layer.cornerRadius = isStick ? 0 : min(corner, min(bounds.width,bounds.height)/2)
        titleLabel.frame = bounds.insetBy(dx: 4, dy: 2)
    }
    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        if isEditing && isStick { return false }
        if isStick { return hypot(point.x-bounds.midX, point.y-bounds.midY) <= min(bounds.width,bounds.height)/2 }
        return super.point(inside: point, with: event)
    }

    override func draw(_ rect: CGRect) {
        guard isStick, let ctx = UIGraphicsGetCurrentContext() else { return }
        let side = min(bounds.width,bounds.height), center = CGPoint(x: bounds.midX, y: bounds.midY)
        guard side > 0 else { return }
        ctx.saveGState()
        ctx.translateBy(x: center.x, y: center.y); ctx.scaleBy(x: side/100, y: side/100)
        // Recessed dark circular base, cardinal chevrons and independently moving thumb.
        let disk = CGRect(x: -48.8, y: -48.8, width: 97.6, height: 97.6)
        ctx.setFillColor(UIColor(white: 0.10, alpha: 0.84).cgColor); ctx.fillEllipse(in: disk)
        ctx.setStrokeColor(UIColor(white: 0.91, alpha: 0.77).cgColor); ctx.setLineWidth(1.2); ctx.strokeEllipse(in: disk)
        ctx.setStrokeColor(UIColor(white: 0.87, alpha: 0.72).cgColor); ctx.setLineWidth(1.55)
        ctx.setLineCap(.round); ctx.setLineJoin(.round)
        for _ in 0..<4 {
            ctx.move(to: CGPoint(x: -3.25,y: -37)); ctx.addLine(to: CGPoint(x: 0,y: -40.25))
            ctx.addLine(to: CGPoint(x: 3.25,y: -37)); ctx.strokePath(); ctx.rotate(by: .pi/2)
        }
        let thumb = CGRect(x: stickVector.x * 20 - 15, y: stickVector.y * 20 - 15, width: 30, height: 30)
        ctx.setFillColor(UIColor(white: isPressed ? 0.78 : 0.56, alpha: 0.98).cgColor)
        ctx.fillEllipse(in: thumb)
        ctx.setStrokeColor(UIColor(white: 0.97, alpha: 0.4).cgColor); ctx.setLineWidth(0.65); ctx.strokeEllipse(in: thumb)
        ctx.restoreGState()
    }
    private func forward(_ touches: Set<UITouch>, _ phase: GameControlsOverlay.TouchPhase) {
        guard let surface = superview else { return }
        for touch in touches {
            onTouch?(identifier, phase, touch.location(in: surface), ObjectIdentifier(touch))
        }
    }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { forward(touches,.began) }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if isEditing || isStick { forward(touches,.moved) }
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { forward(touches,.ended) }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { forward(touches,.cancelled) }
}
