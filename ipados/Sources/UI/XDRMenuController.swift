import UIKit

final class XDRMenuController: UITableViewController {
    struct Item {
        var title: String
        var icon: String? = nil
        var state: Bool? = nil
        var enabled = true
        var destructive = false
        var submenu: [Item]? = nil
        var action: (() -> Void)? = nil
    }

    private let mainItems: [Item]
    private var items: [Item]
    private let rowHeight: CGFloat = 44
    private var showingSettings = false

    init(items: [Item]) {
        mainItems = items
        self.items = items
        super.init(style: .plain)
        modalPresentationStyle = .popover
        resizeMenu()
    }

    required init?(coder: NSCoder) { fatalError("XDRMenuController uses programmatic layout") }

    override func viewDidLoad() {
        super.viewDidLoad()
        tableView.rowHeight = rowHeight
        tableView.backgroundColor = .clear
        tableView.register(UITableViewCell.self, forCellReuseIdentifier: "menuItem")
    }

    private func resizeMenu() {
        preferredContentSize = CGSize(width: 300, height: CGFloat(items.count) * rowHeight)
    }

    override func tableView(_ tableView: UITableView, numberOfRowsInSection section: Int) -> Int {
        items.count
    }

    override func tableView(_ tableView: UITableView, cellForRowAt indexPath: IndexPath) -> UITableViewCell {
        let item = items[indexPath.row]
        let cell = tableView.dequeueReusableCell(withIdentifier: "menuItem", for: indexPath)
        cell.backgroundColor = .clear
        let color: UIColor = item.enabled ? (item.destructive ? .systemRed : .label) : .secondaryLabel
        var content = cell.defaultContentConfiguration()
        content.text = item.title
        content.textProperties.color = color
        content.image = item.icon.flatMap { UIImage(systemName: $0) }
        content.imageProperties.tintColor = color
        cell.contentConfiguration = content
        cell.accessoryType = item.submenu != nil ? .disclosureIndicator : (item.state == true ? .checkmark : .none)
        cell.selectionStyle = item.enabled ? .default : .none
        cell.accessibilityTraits = item.enabled ? .button : [.button, .notEnabled]
        if item.state == true { cell.accessibilityTraits.insert(.selected) }
        return cell
    }

    override func tableView(_ tableView: UITableView, didSelectRowAt indexPath: IndexPath) {
        tableView.deselectRow(at: indexPath, animated: true)
        let item = items[indexPath.row]
        guard item.enabled else { return }
        if let submenu = item.submenu {
            showingSettings = true
            items = [Item(title: "XDR", icon: "chevron.backward")] + submenu
        } else if showingSettings && indexPath.row == 0 {
            showingSettings = false
            items = mainItems
        } else {
            dismiss(animated: true, completion: item.action)
            return
        }
        resizeMenu()
        tableView.reloadData()
        tableView.setContentOffset(.zero, animated: false)
    }
}
