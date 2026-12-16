import UIKit

final class DeviceKeyboardBar: UIView, UITextFieldDelegate {
    var onSendText: ((String, @escaping (Bool) -> Void) -> Void)?
    var onEnter: (() -> Void)?
    var onClose: (() -> Void)?

    private let field = UITextField()
    private let sendButton = UIButton(type: .system)
    private let enterButton = UIButton(type: .system)
    private let closeButton = UIButton(type: .system)
    private let statusLabel = UILabel()
    private var chinese = true
    private var sending = false
    private var sendGeneration: UInt64 = 0

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .secondarySystemGroupedBackground
        layer.cornerRadius = 16
        layer.cornerCurve = .continuous
        isHidden = true
        accessibilityIdentifier = "deviceKeyboardBar"

        field.borderStyle = .roundedRect
        field.returnKeyType = .send
        field.autocapitalizationType = .none
        field.clearButtonMode = .whileEditing
        field.delegate = self
        field.accessibilityIdentifier = "deviceKeyboardDraft"
        field.addTarget(self, action: #selector(draftChanged), for: .editingChanged)

        sendButton.configuration = .filled()
        sendButton.accessibilityIdentifier = "sendDeviceText"
        sendButton.addAction(UIAction { [weak self] _ in self?.send() }, for: .touchUpInside)
        enterButton.configuration = .tinted()
        enterButton.configuration?.image = UIImage(systemName: "return")
        enterButton.addAction(UIAction { [weak self] _ in self?.onEnter?() }, for: .touchUpInside)
        closeButton.configuration = .tinted()
        closeButton.configuration?.image = UIImage(systemName: "keyboard.chevron.compact.down")
        closeButton.addAction(UIAction { [weak self] _ in self?.onClose?() }, for: .touchUpInside)
        for button in [sendButton, enterButton, closeButton] {
            button.setContentHuggingPriority(.required, for: .horizontal)
            button.setContentCompressionResistancePriority(.required, for: .horizontal)
            button.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        }

        statusLabel.font = .preferredFont(forTextStyle: .footnote)
        statusLabel.adjustsFontForContentSizeCategory = true
        statusLabel.textColor = .secondaryLabel
        statusLabel.numberOfLines = 0
        statusLabel.isHidden = true
        let controls = UIStackView(arrangedSubviews: [field, sendButton, enterButton, closeButton])
        controls.spacing = 8
        controls.alignment = .center
        field.heightAnchor.constraint(greaterThanOrEqualToConstant: 40).isActive = true
        let stack = UIStackView(arrangedSubviews: [controls, statusLabel])
        stack.axis = .vertical
        stack.spacing = 6
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 10),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -10),
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 8),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -8)
        ])
    }

    required init?(coder: NSCoder) { fatalError("DeviceKeyboardBar uses programmatic layout") }

    func open(chinese: Bool) {
        self.chinese = chinese
        field.placeholder = chinese ? "输入要发送到 Windows 的文字" : "Type text for Windows"
        field.accessibilityLabel = field.placeholder
        sendButton.configuration?.title = chinese ? "发送" : "Send"
        enterButton.accessibilityLabel = chinese ? "Windows 回车" : "Windows Enter"
        closeButton.accessibilityLabel = chinese ? "收起设备键盘" : "Hide Device Keyboard"
        field.keyboardAppearance = traitCollection.userInterfaceStyle == .dark ? .dark : .light
        isHidden = false
        updateButtons()
        field.becomeFirstResponder()
    }

    func close() {
        sendGeneration &+= 1
        sending = false
        updateButtons()
        field.resignFirstResponder()
        isHidden = true
        setStatus(nil)
    }

    @objc private func draftChanged() {
        if !sending { setStatus(nil) }
        updateButtons()
    }

    func textFieldShouldReturn(_ textField: UITextField) -> Bool {
        send()
        return false
    }

    func textField(_ textField: UITextField, shouldChangeCharactersIn range: NSRange,
                   replacementString string: String) -> Bool {
        !sending
    }

    private func updateButtons() {
        let empty = field.text?.isEmpty != false
        sendButton.isEnabled = !sending && !empty
        enterButton.isEnabled = !sending && empty
    }

    private func setStatus(_ message: String?) {
        statusLabel.text = message
        statusLabel.isHidden = message == nil
        if let message, !isHidden {
            UIAccessibility.post(notification: .announcement, argument: message)
        }
    }

    private func send() {
        guard !sending, let text = field.text, !text.isEmpty, let onSendText else { return }
        guard field.markedTextRange == nil else {
            setStatus(chinese ? "请先确认输入法候选词。" : "Confirm the keyboard suggestion first.")
            return
        }
        guard text.utf8.count <= TxdrProtocol.maxInputTextBytes else {
            setStatus(chinese ? "文字过长，请分段发送。" : "This draft is too long. Send it in smaller parts.")
            return
        }
        sending = true
        sendGeneration &+= 1
        let generation = sendGeneration
        updateButtons()
        setStatus(nil)
        onSendText(text) { [weak self] accepted in
            DispatchQueue.main.async {
                guard let self, self.sendGeneration == generation else { return }
                self.sending = false
                if accepted {
                    if self.field.text == text { self.field.text = nil }
                } else {
                    self.setStatus(self.chinese ? "未收到完整输入确认，请先检查 Windows。" :
                                                   "Input could not be confirmed. Check Windows before resending.")
                }
                self.updateButtons()
            }
        }
    }
}
