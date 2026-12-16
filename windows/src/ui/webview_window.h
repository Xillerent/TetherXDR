#pragma once

#include <windows.h>
#include <memory>
#include <string>
#include <wrl/client.h>
#include <WebView2.h>
#include "core/engine.h"
#include "files/usb_files.h"

namespace tetherxdr {

class WebViewWindow {
public:
    WebViewWindow(HINSTANCE hInst, TetherEngine& engine);
    ~WebViewWindow();

    bool CreateAndShow();
    int RunMessageLoop();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void InitWebView();
    void HandleWebMessage(const std::wstring& jsonW);
    void PushTelemetryToUi();
    void ResizeWebView();

    std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);
    std::wstring ui_url_;
    UsbFiles files_;
    HINSTANCE hinst_;
    TetherEngine& engine_;
    HWND hwnd_ = nullptr;
    bool acrylic_available_ = false;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
};

} // namespace tetherxdr
