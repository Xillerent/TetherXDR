#include <windows.h>
#include <shlwapi.h>
#include <timeapi.h>
#include <cwchar>
#include <shobjidl.h>

#include "core/logger.h"
#include "core/engine.h"
#include "ui/webview_window.h"

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR commandLine, int) {
    SetCurrentProcessExplicitAppUserModelID(L"TetherXDR.Windows.Host");
    const bool prepareDisplay = std::wcscmp(commandLine, L"--initialize-display") == 0;
    const bool verifyFiles = std::wcscmp(commandLine, L"--verify-files-ui") == 0;
    // Only one host process can manage the display topology in a Windows session.
    HANDLE hostInstance = CreateMutexW(nullptr, FALSE, verifyFiles ? nullptr : L"Local\\TetherXDRHost");
    if (!hostInstance) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hostInstance);
        if (!prepareDisplay) MessageBoxW(nullptr, L"TetherXDR is already running.", L"TetherXDR", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t exeDir[32768]{};
    GetModuleFileNameW(nullptr, exeDir, ARRAYSIZE(exeDir));
    PathRemoveFileSpecW(exeDir);
    tetherxdr::Logger::Instance().Init(std::wstring(exeDir) + L"\\tetherxdr.log");
    TXDR_LOG_INFO("=== TetherXDR " TETHERXDR_VERSION_TAG " Starting ===");

    if (prepareDisplay) {
        tetherxdr::VddManager display;
        // A newly installed driver can expose its CCD target after the PnP device appears.
        for (int attempt = 0; attempt < 30; ++attempt) {
            if (display.EnsureVirtualDisplayDetached(true)) {
                CloseHandle(hostInstance);
                return 0;
            }
            Sleep(100);
        }
        CloseHandle(hostInstance);
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1); // Keep precise frame pacing at high refresh rates.
    tetherxdr::TetherEngine engine;
    if (!verifyFiles) engine.Start();

    tetherxdr::WebViewWindow window(hInstance, engine);
    int exitCode = 0;
    if (window.CreateAndShow()) {
        exitCode = window.RunMessageLoop();
    }

    engine.Stop();
    timeEndPeriod(1);
    CoUninitialize();
    CloseHandle(hostInstance);
    return exitCode;
}
