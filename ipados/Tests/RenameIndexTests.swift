import Foundation

@main
struct RenameIndexTests {
    static func main() {
        let suite = "RenameTest." + UUID().uuidString
        let store = UserDefaults(suiteName: suite)!
        defer { store.removePersistentDomain(forName: suite) }
        let index = RenameIndex("domain", storage: store)
        let original = "ies/未命名文件夹"
        let child = original + "/a.txt"
        index.renamed(original, to: "ies/测试")
        precondition(index.path(for: child) == "ies/测试/a.txt")
        precondition(index.identity(for: "ies/测试") == original)
        let reused = index.identity(for: original)
        precondition(reused != original && index.path(for: reused) == original)
        index.renamed("ies/测试/a.txt", to: "ies/测试/ABC.txt")
        index.renamed("ies/测试", to: "ies/完成")
        let restored = RenameIndex("domain", storage: store)
        precondition(restored.path(for: child) == "ies/完成/ABC.txt")
        precondition(restored.identity(for: "ies/完成/ABC.txt") == child)
        precondition(restored.path(for: "ies/完成/ABC.txt") == nil)
        precondition(restored.identity(for: "ies/测试2/a.txt") == "ies/测试2/a.txt")
        restored.renamed("ies/完成", to: "ies/测试")
        precondition(restored.path(for: child) == "ies/测试/ABC.txt")
        precondition(restored.path(for: reused) == original)
        print("Rename identity checks passed")
    }
}
