"""Source wiring regression checks for UIKit scene lifecycle (Windows compatible)."""
from pathlib import Path
import unittest

SOURCE = (Path(__file__).resolve().parents[1] / "Sources/UI/DisplayViewController.swift").read_text(encoding="utf-8")


class SceneInputWiringTests(unittest.TestCase):
    def test_missed_callback_uses_own_window_scene(self):
        body = SOURCE.split("func startHudTimer()", 1)[1].split("self.refreshPeripherals()", 1)[0]
        self.assertIn("viewIfLoaded?.window?.windowScene", body)
        self.assertIn("scene.activationState == .foregroundActive", body)
        self.assertIn("self.setVirtualKeyboardSceneActive(foreground)", body)
        self.assertNotIn("keyboardHostLocked =", body)
        self.assertNotIn("desktopCapturePaused =", body)

    def test_scene_resume_recomputes_all_forwarding(self):
        body = SOURCE.split("func setVirtualKeyboardSceneActive(", 1)[1].split("private func updateVirtualKeyboard()", 1)[0]
        self.assertIn("virtualKeyboardSceneActive = active", body)
        self.assertIn("updateInputForwarding()", body)
        for release in ("keyboardOverlay.releaseAll()", "gameControlsOverlay.releaseAll()",
                        "releasePhysicalKeys()", "refreshPeripherals(suspend: true)", "sendInputReset()"):
            self.assertIn(release, body)

    def test_ack_is_scoped_to_selected_transport(self):
        self.assertIn("self.connectionPreferences.webRTC == fromRTC", SOURCE)
        self.assertIn("server.onHelloAck = { handleHelloAck($0, false) }", SOURCE)
        self.assertIn("webRTC.onHelloAck = { handleHelloAck($0, true) }", SOURCE)

    def test_authoritative_resume_recomputes_forwarding(self):
        display = SOURCE.split("server.onDisplayState =", 1)[1].split("server.onDesktopCaptureState =", 1)[0]
        self.assertIn("state == .pcLockedOrSleep || state == .active", display)
        self.assertIn("self.updateInputForwarding()", display)
        desktop = SOURCE.split("func updateDesktopCaptureState(", 1)[1].split("private var localizedConnectionStatus", 1)[0]
        self.assertIn("desktopCapturePaused = state == .paused", desktop)
        self.assertIn("updateInputForwarding()", desktop)

    def test_inactive_scene_cannot_capture_touch_or_mouse(self):
        body = SOURCE.split("private func updateInputForwarding()", 1)[1].split("private func resetInputForwarding()", 1)[0]
        for setter in ("setMouseInputEnabled", "setInputCaptureEnabled"):
            self.assertIn(setter + "(virtualKeyboardSceneActive &&", body)
        self.assertIn("updateVirtualKeyboard()", body)
        self.assertIn("updateGameControls()", body)


if __name__ == "__main__":
    unittest.main()
