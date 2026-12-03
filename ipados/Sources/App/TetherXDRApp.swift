import UIKit

@main
final class AppDelegate: UIResponder, UIApplicationDelegate {}

final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let win = UIWindow(windowScene: windowScene)
        win.rootViewController = DisplayViewController()
        self.window = win
        win.makeKeyAndVisible()
    }

    func sceneWillEnterForeground(_ scene: UIScene) {
        guard let display = window?.rootViewController as? DisplayViewController else { return }
        display.loadViewIfNeeded()
        display.resumeListener()
    }

    func sceneDidEnterBackground(_ scene: UIScene) {
        (window?.rootViewController as? DisplayViewController)?.suspendListener()
    }
}
