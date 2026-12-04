import UIKit

final class XDRMenuController: UITableViewController {
    struct Item {
        var title: String
        var icon: String? = nil
        var enabled = true
        var destructive = false
        var opensPage = false
        var action: (() -> Void)? = nil
    }

    private let items: [Item]
    private let estimatedRowHeight: CGFloat = 56

    init(items: [Item]) {
        self.items = items
        super.init(style: .plain)
        modalPresentationStyle = .popover
        preferredContentSize = CGSize(width: 350, height: CGFloat(items.count) * estimatedRowHeight + 16)
    }

    required init?(coder: NSCoder) { fatalError("XDRMenuController uses programmatic layout") }

    override func viewDidLoad() {
        super.viewDidLoad()
        tableView.rowHeight = UITableView.automaticDimension
        tableView.estimatedRowHeight = estimatedRowHeight
        tableView.backgroundColor = .clear
        tableView.contentInset.top = 8
        tableView.contentInset.bottom = 8
        tableView.register(UITableViewCell.self, forCellReuseIdentifier: "menuItem")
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
        content.textProperties.numberOfLines = 0
        content.directionalLayoutMargins = NSDirectionalEdgeInsets(top: 16, leading: 20, bottom: 16, trailing: 20)
        content.image = item.icon.flatMap { UIImage(systemName: $0) }
        content.imageProperties.tintColor = color
        cell.contentConfiguration = content
        cell.accessoryType = item.opensPage ? .disclosureIndicator : .none
        cell.selectionStyle = item.enabled ? .default : .none
        cell.accessibilityTraits = item.enabled ? .button : [.button, .notEnabled]
        return cell
    }

    override func tableView(_ tableView: UITableView, didSelectRowAt indexPath: IndexPath) {
        tableView.deselectRow(at: indexPath, animated: true)
        let item = items[indexPath.row]
        guard item.enabled else { return }
        dismiss(animated: true, completion: item.action)
    }
}
