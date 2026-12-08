#pragma once

#include <windows.h>
#include <wrl/client.h>
#include <WebView2.h>
#include "core/engine.h"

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

    HINSTANCE hinst_;
    TetherEngine& engine_;
    HWND hwnd_ = nullptr;
    bool acrylic_available_ = false;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
};

} // namespace tetherxdr
