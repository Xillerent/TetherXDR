import UIKit

@main
final class AppDelegate: UIResponder, UIApplicationDelegate {}

final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let win = UIWindow(windowScene: windowScene)
        win.rootViewController = DisplayViewController()
        XDRAppAppearance.load().apply(to: win)
        self.window = win
        win.makeKeyAndVisible()
    }

    func sceneWillEnterForeground(_ scene: UIScene) {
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
        (window?.rootViewController as? DisplayViewController)?.suspendListener()
    }
}
