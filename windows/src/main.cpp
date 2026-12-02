#include <windows.h>
#include <shlwapi.h>
#include <timeapi.h>

#include "core/logger.h"
#include "core/engine.h"
#include "ui/webview_window.h"

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1); // 1ms Windows scheduler resolution for rock-solid 120Hz frame pacing

    wchar_t exeDir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exeDir, MAX_PATH);
    PathRemoveFileSpecW(exeDir);
    tetherxdr::Logger::Instance().Init(std::wstring(exeDir) + L"\\tetherxdr.log");
    TXDR_LOG_INFO("=== TetherXDR v0.1.0-alpha.6 Starting ===");

    tetherxdr::TetherEngine engine;
    engine.Start();

    tetherxdr::WebViewWindow window(hInstance, engine);
    int exitCode = 0;
    if (window.CreateAndShow()) {
        exitCode = window.RunMessageLoop();
    }

    engine.Stop();
    timeEndPeriod(1);
    CoUninitialize();
    return exitCode;
}
