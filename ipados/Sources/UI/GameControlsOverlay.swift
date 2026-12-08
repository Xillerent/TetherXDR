import UIKit

/// Game-only controls, with a multi-touch eight-way stick and independently positioned actions.
final class GameControlsOverlay: UIView {
    var onKeysChanged: (([UInt8]) -> Void)?
    var onMouseChanged: ((UInt8) -> Void)?
    var onLayoutChanged: ((GameMappingLayout) -> Void)?

    private(set) var layout = GameMappingLayout.load()
    private var chinese = false
    private var inputEnabled = false
    private var editing = false
    private var views: [String: GameControlView] = [:]
    private var mouseButtonsByTouch: [String: UInt8] = [:]
    private var keyState = GameMappingKeyState()
    private var activeTouches: [String: Set<ObjectIdentifier>] = [:]

    override init(frame: CGRect) { super.init(frame: frame); isMultipleTouchEnabled = true; backgroundColor = .clear }
    required init?(coder: NSCoder) { super.init(coder: coder); isMultipleTouchEnabled = true; backgroundColor = .clear }

    override var isHidden: Bool { didSet { if isHidden { releaseAll() } } }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        !isHidden && views.values.contains { !$0.isHidden && $0.frame.contains(point) }
    }

    func apply(layout: GameMappingLayout, chinese: Bool) {
        releaseAll()
        self.layout = layout.sanitized
        self.chinese = chinese
        rebuild()
    }

    func setInputEnabled(_ enabled: Bool) {
        guard inputEnabled != enabled else { return }
        inputEnabled = enabled
        if !enabled { releaseAll() }
    }

    func setEditing(_ enabled: Bool) {
        guard editing != enabled else { return }
        editing = enabled
        if enabled { releaseAll() }
        for view in views.values { view.isEditing = enabled; view.alpha = enabled ? 1 : CGFloat(view.opacity * layout.buttonOpacity) }
    }

    func releaseAll() {
        let hadKeys = !keyState.usages.isEmpty
        let hadMouseButtons = !mouseButtonsByTouch.isEmpty
        mouseButtonsByTouch.removeAll()
        keyState.clear()
        activeTouches.removeAll()
        if hadKeys { onKeysChanged?([]) }
        if hadMouseButtons { onMouseChanged?(0) }
        for control in views.values { control.isPressed = false }
    }

    private func rebuild() {
        views.values.forEach { $0.removeFromSuperview() }
        views.removeAll()
        for model in layout.controls {
            let control = GameControlView(frame: .zero)
            control.label = model.label.isEmpty && isStick(model) ? "✣" : model.label
            control.isStick = isStick(model)
            control.opacity = model.opacity * layout.buttonOpacity
            control.isEditing = editing
            control.backgroundColor = UIColor.secondarySystemBackground.withAlphaComponent(0.78)
            control.layer.borderColor = UIColor.white.withAlphaComponent(0.34).cgColor
            control.layer.borderWidth = 1
            control.layer.cornerRadius = control.isStick ? 999 : min(CGFloat(model.size) * 0.28, 22)
            control.titleLabel.textColor = .label
            control.titleLabel.font = .systemFont(ofSize: control.isStick ? 34 : max(15, CGFloat(model.size) * 0.25), weight: .semibold)
            control.opacity = model.opacity * layout.buttonOpacity
            control.identifier = model.id
            control.onTouch = { [weak self] identifier, phase, point, owner in self?.handle(identifier, phase: phase, point: point, owner: owner) }
            addSubview(control)
            views[model.id] = control
        }
        setNeedsLayout()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        for model in layout.controls {
            guard let control = views[model.id] else { continue }
            let size = CGFloat(model.size)
            control.frame = CGRect(x: CGFloat(model.x) * max(0, bounds.width - size),
                                   y: CGFloat(model.y) * max(0, bounds.height - size), width: size, height: size)
        }
    }

    private func isStick(_ control: GameMappingControl) -> Bool { if case .stick = control.kind { return true }; return false }

    private func handle(_ id: String, phase: GameControlView.Phase, point: CGPoint, owner: ObjectIdentifier) {
        if editing {
            switch phase {
            case .began: break
            case .moved:
                guard let index = layout.controls.firstIndex(where: { $0.id == id }), let control = views[id] else { return }
                let sx = max(0, bounds.width - control.bounds.width), sy = max(0, bounds.height - control.bounds.height)
                if sx > 0 { layout.controls[index].x = min(1, max(0, layout.controls[index].x + Double(point.x / sx))) }
                if sy > 0 { layout.controls[index].y = min(1, max(0, layout.controls[index].y + Double(point.y / sy))) }
                setNeedsLayout(); layoutSubviews(); layout.save(); onLayoutChanged?(layout)
            case .ended: break
            }
            return
        }
        guard inputEnabled, let model = layout.controls.first(where: { $0.id == id }) else { return }
        let usages: [UInt8]
        switch model.kind { case let .key(keys): usages = keys; case .stick: usages = directionKeys(point, in: views[id]?.bounds ?? .zero); case .mouse: usages = [] }
        switch phase {
        case .began, .moved:
            if phase == .began { activeTouches[id, default: []].insert(owner) }
            let touchID = String(describing: owner)
            if case .stick = model.kind { keyState.update(usages, for: touchID) }
            if case let .mouse(button) = model.kind, phase == .began { mouseButtonsByTouch[String(describing: owner)] = button; views[id]?.isPressed = true }
            else if !usages.isEmpty { keyState.update(usages, for: touchID); views[id]?.isPressed = true }
            publish()
        case .ended:
            keyState.release(String(describing: owner))
            activeTouches[id]?.remove(owner)
            if activeTouches[id]?.isEmpty == true {
                activeTouches.removeValue(forKey: id)
                if case .mouse(_) = model.kind { mouseButtonsByTouch.removeValue(forKey: String(describing: owner)) }
                views[id]?.isPressed = false
            }
            publish()
        }
    }

    private func directionKeys(_ point: CGPoint, in rect: CGRect) -> [UInt8] {
        guard rect.width > 0, rect.height > 0 else { return [] }
        let dx = (point.x - rect.midX) / (rect.width / 2), dy = (point.y - rect.midY) / (rect.height / 2)
        return GameMappingLayout.directionKeys(dx: Double(dx), dy: Double(dy), mappings: layout.movementUsages)
    }

    private func publish() {
        onKeysChanged?(keyState.usages)
        let buttons = Set(mouseButtonsByTouch.values).reduce(UInt8(0)) { $0 | $1 }
        onMouseChanged?(buttons)
    }
}

private final class GameControlView: UIView {
    enum Phase: Equatable { case began, moved, ended }
    var identifier = ""
    var label = "" { didSet { titleLabel.text = label } }
    var opacity: Double = 1
    var isStick = false
    var isEditing = false { didSet { setNeedsDisplay() } }
    var isPressed = false { didSet { backgroundColor = isPressed ? .systemBlue.withAlphaComponent(0.85) : .secondarySystemBackground.withAlphaComponent(0.78) } }
    var onTouch: ((String, Phase, CGPoint, ObjectIdentifier) -> Void)?
    let titleLabel = UILabel()
    private var previousPoint: CGPoint?

    override init(frame: CGRect) { super.init(frame: frame); configure() }
    required init?(coder: NSCoder) { super.init(coder: coder); configure() }
    private func configure() { isMultipleTouchEnabled = true; titleLabel.textAlignment = .center; titleLabel.translatesAutoresizingMaskIntoConstraints = false; addSubview(titleLabel); NSLayoutConstraint.activate([titleLabel.centerXAnchor.constraint(equalTo: centerXAnchor), titleLabel.centerYAnchor.constraint(equalTo: centerYAnchor)]) }
    private var previousPoints: [ObjectIdentifier: CGPoint] = [:]
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { for touch in touches { let point = touch.location(in: self); let owner = ObjectIdentifier(touch); previousPoints[owner] = point; onTouch?(identifier, .began, point, owner) } }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { for touch in touches { let point = touch.location(in: self); let owner = ObjectIdentifier(touch); if isEditing, let previous = previousPoints[owner] { onTouch?(identifier, .moved, CGPoint(x: point.x - previous.x, y: point.y - previous.y), owner) } else if isStick { onTouch?(identifier, .moved, point, owner) }; previousPoints[owner] = point } }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { for touch in touches { let owner = ObjectIdentifier(touch); previousPoints.removeValue(forKey: owner); onTouch?(identifier, .ended, .zero, owner) } }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { touchesEnded(touches, with: event) }
}
