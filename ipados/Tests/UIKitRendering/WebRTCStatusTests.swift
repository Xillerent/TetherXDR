import XCTest
@testable import TetherXDR

final class WebRTCStatusTests: XCTestCase {
    func testConnectedPathLocalizationAndEnglishPassthrough() {
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Connected · Direct UDP", chinese: true), "已连接 · UDP 直连")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Connected · TURN relay", chinese: true), "已连接 · TURN 中继")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Connected · Direct UDP", chinese: false), "Connected · Direct UDP")
    }

    func testDynamicReconnectCountLocalization() {
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Reconnecting WebRTC · attempt 3/6", chinese: true), "正在重新连接 WebRTC · 第 3/6 次")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Reconnecting WebRTC · attempt 3/6", chinese: false), "Reconnecting WebRTC · attempt 3/6")
    }

    func testKnownAndUnknownStatuses() {
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Checking ICE path", chinese: true), "正在检查 ICE 连接路径")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Disconnected", chinese: true), "已断开连接")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Future status", chinese: true), "Future status")
        XCTAssertEqual(WebRTCRemoteClient.localizedStatus("Reconnecting WebRTC · attempt x/6", chinese: true), "Reconnecting WebRTC · attempt x/6")
    }
}
