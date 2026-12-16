import UIKit

@main
final class AppDelegate: UIResponder, UIApplicationDelegate {}

final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?

    func sceneDidDisconnect(_ scene: UIScene) {
        USBFolderSync.shared.setForeground(false)
    }

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let win = UIWindow(windowScene: windowScene)
        win.rootViewController = DisplayViewController()
        XDRAppAppearance.load().apply(to: win)
        self.window = win
        win.makeKeyAndVisible()
        USBFolderSync.shared.setForeground(true)
    }

    func sceneWillEnterForeground(_ scene: UIScene) {
        USBFolderSync.shared.setForeground(true)
        guard let display = window?.rootViewController as? DisplayViewController else { return }
        display.loadViewIfNeeded()
        display.resumeListener()
    }

    func sceneDidBecomeActive(_ scene: UIScene) {
        (window?.rootViewController as? DisplayViewController)?.setVirtualKeyboardSceneActive(true)
    }

    func sceneWillResignActive(_ scene: UIScene) {
        (window?.rootViewController as? DisplayViewController)?.setVirtualKeyboardSceneActive(false)
    }

    func sceneDidEnterBackground(_ scene: UIScene) {
        USBFolderSync.shared.setForeground(false)
        (window?.rootViewController as? DisplayViewController)?.suspendListener()
    }
}
