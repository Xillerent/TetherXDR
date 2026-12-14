// Live, synthetic-only VDD -> DXGI capture -> NVENC smoke test.
// It is inert unless invoked with --run-live. The only window it creates is an
// opaque synthetic color-bar surface over the verified MttVDD desktop rectangle.
#include "vdd/vdd_manager.h"
#include "capture/dxgi_capture.h"
#include "encode/nvenc_encoder.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace tetherxdr;

namespace {
constexpr uint16_t kWidth = 2420;
constexpr uint16_t kHeight = 1668;
constexpr uint16_t kRefreshHz = 120;
constexpr std::array<COLORREF, 8> kBars = {
    RGB(0, 0, 0), RGB(0, 0, 255), RGB(0, 255, 0), RGB(0, 255, 255),
    RGB(255, 0, 0), RGB(255, 0, 255), RGB(255, 255, 0), RGB(255, 255, 255)
};
LONG g_patternFrame = 0;
WNDPROC g_staticWindowProc = nullptr;
bool g_scrollMode = false;
bool g_scrollBlitFailed = false;
HDC g_scrollDc = nullptr;
HBITMAP g_scrollBitmap = nullptr;
HGDIOBJ g_scrollPreviousBitmap = nullptr;
LONG g_scrollHeight = 0;

bool DestroyScrollDocument() {
    bool clean = true;
    if (g_scrollDc && g_scrollPreviousBitmap) {
        HGDIOBJ restored = SelectObject(g_scrollDc, g_scrollPreviousBitmap);
        if (!restored || restored == HGDI_ERROR) clean = false;
    }
    if (g_scrollBitmap && !DeleteObject(g_scrollBitmap)) clean = false;
    if (g_scrollDc && !DeleteDC(g_scrollDc)) clean = false;
    g_scrollDc = nullptr;
    g_scrollBitmap = nullptr;
    g_scrollPreviousBitmap = nullptr;
    g_scrollHeight = 0;
    return clean;
}

bool CreateScrollDocument(HWND window) {
    RECT client{};
    if (!GetClientRect(window, &client)) return false;
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    HDC windowDc = GetDC(window);
    if (!windowDc) return false;
    g_scrollDc = CreateCompatibleDC(windowDc);
    g_scrollBitmap = CreateCompatibleBitmap(windowDc, width, height * 2);
    ReleaseDC(window, windowDc);
    if (!g_scrollDc || !g_scrollBitmap) {
        DestroyScrollDocument();
        return false;
    }
    g_scrollPreviousBitmap = SelectObject(g_scrollDc, g_scrollBitmap);
    if (!g_scrollPreviousBitmap || g_scrollPreviousBitmap == HGDI_ERROR) {
        g_scrollPreviousBitmap = nullptr;
        DestroyScrollDocument();
        return false;
    }

    const COLORREF stripeA = RGB(244, 247, 250);
    const COLORREF stripeB = RGB(188, 211, 228);
    HBRUSH brushA = CreateSolidBrush(stripeA);
    HBRUSH brushB = CreateSolidBrush(stripeB);
    if (!brushA || !brushB) {
        if (brushA) DeleteObject(brushA);
        if (brushB) DeleteObject(brushB);
        DestroyScrollDocument();
        return false;
    }
    for (int y = 0; y < height; ++y) {
        RECT row{0, y, width, y + 1};
        FillRect(g_scrollDc, &row, (y & 1) ? brushA : brushB);
    }
    DeleteObject(brushA);
    DeleteObject(brushB);

    HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(52, 91, 124));
    HPEN accentPen = CreatePen(PS_SOLID, 3, RGB(0, 126, 167));
    HBRUSH shapeBrush = CreateSolidBrush(RGB(235, 99, 52));
    if (!gridPen || !accentPen || !shapeBrush) {
        if (gridPen) DeleteObject(gridPen);
        if (accentPen) DeleteObject(accentPen);
        if (shapeBrush) DeleteObject(shapeBrush);
        DestroyScrollDocument();
        return false;
    }
    HGDIOBJ oldPen = SelectObject(g_scrollDc, gridPen);
    if (!oldPen || oldPen == HGDI_ERROR) {
        DeleteObject(gridPen);
        DeleteObject(accentPen);
        DeleteObject(shapeBrush);
        DestroyScrollDocument();
        return false;
    }
    for (int x = 0; x < width; x += 32) {
        MoveToEx(g_scrollDc, x, 0, nullptr);
        LineTo(g_scrollDc, x, height);
    }
    HGDIOBJ gridSelection = SelectObject(g_scrollDc, accentPen);
    if (!gridSelection || gridSelection == HGDI_ERROR) {
        SelectObject(g_scrollDc, oldPen);
        DeleteObject(gridPen);
        DeleteObject(accentPen);
        DeleteObject(shapeBrush);
        DestroyScrollDocument();
        return false;
    }
    SetBkMode(g_scrollDc, TRANSPARENT);
    SetTextColor(g_scrollDc, RGB(18, 34, 52));
    for (int y = 40, row = 0; y + 28 < height; y += 48, ++row) {
        MoveToEx(g_scrollDc, 24, y + 30, nullptr);
        LineTo(g_scrollDc, width - 24, y + 30);
        RECT label{36, y, width - 36, y + 25};
        wchar_t text[96]{};
        swprintf_s(text, L"STREAM DOCUMENT  %04d   |   GRID / CHROMA / EDGE DETAIL", row);
        DrawTextW(g_scrollDc, text, -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        const int shapeX = width - 180 - (row % 5) * 54;
        RECT shape{shapeX, y + 5, shapeX + 22, y + 27};
        FillRect(g_scrollDc, &shape, shapeBrush);
        Ellipse(g_scrollDc, shapeX + 36, y + 5, shapeX + 58, y + 27);
        Rectangle(g_scrollDc, shapeX + 72, y + 5, shapeX + 96, y + 27);
    }
    SelectObject(g_scrollDc, oldPen);
    DeleteObject(gridPen);
    DeleteObject(accentPen);
    DeleteObject(shapeBrush);
    if (!BitBlt(g_scrollDc, 0, height, width, height, g_scrollDc, 0, 0, SRCCOPY) || !GdiFlush()) {
        DestroyScrollDocument();
        return false;
    }
    g_scrollHeight = height;
    return true;
}

LRESULT CALLBACK PatternWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);
        const LONG width = client.right - client.left;
        if (g_scrollMode && g_scrollDc && g_scrollHeight > 0) {
            const LONG sourceY = (g_patternFrame * 7) % g_scrollHeight;
            if (!BitBlt(dc, 0, 0, width, client.bottom, g_scrollDc, 0, sourceY, SRCCOPY) || !GdiFlush())
                g_scrollBlitFailed = true;
            EndPaint(hwnd, &ps);
            return 0;
        }
        for (size_t i = 0; i < kBars.size(); ++i) {
            RECT bar{static_cast<LONG>((static_cast<int64_t>(width) * i) / kBars.size()), 0,
                     static_cast<LONG>((static_cast<int64_t>(width) * (i + 1)) / kBars.size()), client.bottom};
            HBRUSH brush = CreateSolidBrush(kBars[i]);
            FillRect(dc, &bar, brush);
            DeleteObject(brush);
        }
        const LONG markerLeft = 60 + (g_patternFrame * 185) % (width - 180);
        RECT marker{markerLeft, 160, markerLeft + 80, 220};
        HBRUSH markerBrush = CreateSolidBrush(RGB(255, 128, 0));
        FillRect(dc, &marker, markerBrush);
        DeleteObject(markerBrush);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT label{24, 24, width - 24, 100};
        DrawTextW(dc, L"TETHERXDR SYNTHETIC MttVDD CAPTURE TEST", -1, &label,
                  DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return g_staticWindowProc ? CallWindowProcW(g_staticWindowProc, hwnd, message, wParam, lParam)
                              : DefWindowProcW(hwnd, message, wParam, lParam);
}

bool RectsOverlap(const RECT& a, const RECT& b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

bool IsIsolatedVirtualRect(const MonitorTargetInfo& target) {
    for (DWORD i = 0;; ++i) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, i, &device, 0)) break;
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || target.device_name == device.DeviceName) continue;
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) continue;
        RECT other{mode.dmPosition.x, mode.dmPosition.y,
                   mode.dmPosition.x + static_cast<LONG>(mode.dmPelsWidth),
                   mode.dmPosition.y + static_cast<LONG>(mode.dmPelsHeight)};
        if (RectsOverlap(target.desktop_rect, other)) {
            std::wcerr << L"Refusing live test: MttVDD rectangle overlaps another attached display ("
                       << device.DeviceName << L").\n";
            return false;
        }
    }
    return true;
}

bool VerifyDesktopPattern(HWND window, int frameIndex, int attempts = 1) {
    if (!IsWindow(window) || !IsWindowVisible(window)) {
        std::cerr << "Pattern window is not actually visible.\n";
        return false;
    }
    RECT client{};
    POINT origin{0, 0};
    if (!GetClientRect(window, &client) || !ClientToScreen(window, &origin)) return false;
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 220) return false;

    HDC desktop = GetDC(nullptr);
    if (!desktop) {
        std::cerr << "Could not read desktop pixels for the virtual-output check.\n";
        return false;
    }
    bool valid = false;
    if (g_scrollMode) {
        // Both 24 px margins are clear of text, shapes and horizontal strokes.
        // Avoid the vertical grid at multiples of 32. A capture outline can
        // cover the old x=2 probe, so compare both stripes in BOTH margins.
        if (width < 512 || !g_scrollDc || g_scrollHeight != height || g_scrollBlitFailed) {
            ReleaseDC(nullptr, desktop);
            std::cerr << "Invalid scroll document or paint: size=" << width << 'x' << height
                      << " documentHeight=" << g_scrollHeight << " blitFailed=" << g_scrollBlitFailed << '\n';
            return false;
        }
        const int rightX = (width - 16) % 32 == 0 ? width - 12 : width - 16;
        const int y = height / 2;
        const int sourceY = (frameIndex * 7) % height + y;
        const auto matches = [](COLORREF actual, COLORREF expected) {
            return actual != CLR_INVALID &&
                std::abs(static_cast<int>(GetRValue(actual)) - GetRValue(expected)) <= 32 &&
                std::abs(static_cast<int>(GetGValue(actual)) - GetGValue(expected)) <= 32 &&
                std::abs(static_cast<int>(GetBValue(actual)) - GetBValue(expected)) <= 32;
        };
        struct Probe {
            int x;
            int row;
            COLORREF expected = CLR_INVALID;
            COLORREF document = CLR_INVALID;
            COLORREF desktop = CLR_INVALID;
        };
        std::array<Probe, 5> probes{{{16, 0}, {16, 1}, {rightX, 0}, {rightX, 1}, {2, 0}}};
        for (auto& probe : probes) {
            const int row = sourceY + probe.row;
            probe.expected = ((row % height) & 1) ? RGB(244, 247, 250) : RGB(188, 211, 228);
            probe.document = GetPixel(g_scrollDc, probe.x, row);
        }
        for (int attempt = 0; attempt < attempts && !valid; ++attempt) {
            valid = true;
            for (auto& probe : probes) {
                probe.desktop = GetPixel(desktop, origin.x + probe.x, origin.y + y + probe.row);
                if (!matches(probe.document, probe.expected) ||
                    (probe.x != 2 && !matches(probe.desktop, probe.expected))) valid = false;
            }
            if (!valid && attempt + 1 < attempts) Sleep(10);
        }
        ReleaseDC(nullptr, desktop);
        const auto& edge = probes.back();
        if (!valid || !matches(edge.desktop, edge.expected)) {
            auto& log = valid ? std::cout : std::cerr;
            const auto rgb = [&](COLORREF color) {
                if (color == CLR_INVALID) log << "invalid";
                else log << int(GetRValue(color)) << ',' << int(GetGValue(color)) << ',' << int(GetBValue(color));
            };
            log << (valid ? "Scroll interior verified; edge differs" : "Desktop pixel verification failed for synthetic scroll")
                << " frame=" << frameIndex << " origin=" << origin.x << ',' << origin.y
                << " size=" << width << 'x' << height << " sourceY=" << sourceY << '\n';
            for (const auto& probe : probes) {
                log << "  x=" << probe.x << " y=" << y + probe.row << " expected=";
                rgb(probe.expected);
                log << " document=";
                rgb(probe.document);
                log << " desktop=";
                rgb(probe.desktop);
                log << '\n';
            }
        }
        return valid;
    }
    COLORREF actualMarker = CLR_INVALID;
    COLORREF actualBar = CLR_INVALID;
    size_t failedBar = kBars.size();
    for (int attempt = 0; attempt < attempts && !valid; ++attempt) {
        valid = true;
        failedBar = kBars.size();
        for (size_t i = 0; i < kBars.size(); ++i) {
            const int x = static_cast<int>((static_cast<int64_t>(2 * i + 1) * width) / (2 * kBars.size()));
            const COLORREF actual = GetPixel(desktop, origin.x + x, origin.y + height / 2);
            const COLORREF expected = kBars[i];
            if (actual == CLR_INVALID ||
                std::abs(static_cast<int>(GetRValue(actual)) - GetRValue(expected)) > 32 ||
                std::abs(static_cast<int>(GetGValue(actual)) - GetGValue(expected)) > 32 ||
                std::abs(static_cast<int>(GetBValue(actual)) - GetBValue(expected)) > 32) {
                failedBar = i;
                actualBar = actual;
                valid = false;
                break;
            }
        }
        const int markerX = 60 + (frameIndex * 185) % (width - 180) + 40;
        actualMarker = GetPixel(desktop, origin.x + markerX, origin.y + 190);
        if (actualMarker == CLR_INVALID ||
            std::abs(static_cast<int>(GetRValue(actualMarker)) - 255) > 32 ||
            std::abs(static_cast<int>(GetGValue(actualMarker)) - 128) > 32 ||
            std::abs(static_cast<int>(GetBValue(actualMarker)) - 0) > 32) {
            valid = false;
        }
        if (!valid && attempt + 1 < attempts) Sleep(10);
    }
    ReleaseDC(nullptr, desktop);
    if (!valid) {
        std::cerr << "Desktop pixel verification failed for frame " << frameIndex;
        if (failedBar < kBars.size()) {
            std::cerr << "; bar " << failedBar << " RGB=";
            if (actualBar == CLR_INVALID) std::cerr << "invalid";
            else std::cerr << static_cast<int>(GetRValue(actualBar)) << ','
                           << static_cast<int>(GetGValue(actualBar)) << ','
                           << static_cast<int>(GetBValue(actualBar));
        }
        std::cerr << "; marker RGB=";
        if (actualMarker == CLR_INVALID) std::cerr << "invalid";
        else std::cerr << static_cast<int>(GetRValue(actualMarker)) << ','
                       << static_cast<int>(GetGValue(actualMarker)) << ','
                       << static_cast<int>(GetBValue(actualMarker));
        std::cerr << ".\n";
    }
    return valid;
}

struct LiveCleanup {
    VddManager& manager;
    HWND window = nullptr;
    bool restored = false;
    ~LiveCleanup() {
        CloseWindow();
        if (!restored) manager.DeactivateVirtualDisplay();
    }
    void CloseWindow() {
        if (window) { DestroyWindow(window); window = nullptr; }
    }
    bool CloseAndRestore() {
        CloseWindow();
        restored = manager.DeactivateVirtualDisplay();
        return restored;
    }
};

bool CreateBarsWindow(const MonitorTargetInfo& target, HWND& outWindow) {
    const LONG width = target.desktop_rect.right - target.desktop_rect.left;
    const LONG height = target.desktop_rect.bottom - target.desktop_rect.top;
    if (width <= 0 || height <= 0 || static_cast<uint32_t>(width) != target.width ||
        static_cast<uint32_t>(height) != target.height) return false;
    SetLastError(ERROR_SUCCESS);
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"STATIC", L"TetherXDR synthetic MttVDD capture pattern", WS_POPUP,
        target.desktop_rect.left, target.desktop_rect.top, width, height,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        const DWORD error = GetLastError();
        std::wcerr << L"Could not create the virtual-output-only pattern window (" << error << L").\n";
        return false;
    }
    SetLastError(ERROR_SUCCESS);
    g_staticWindowProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PatternWindowProc)));
    if (!g_staticWindowProc && GetLastError() != ERROR_SUCCESS) {
        std::wcerr << L"Could not install the synthetic pattern paint handler (" << GetLastError() << L").\n";
        DestroyWindow(window);
        return false;
    }
    if (g_scrollMode && !CreateScrollDocument(window)) {
        std::wcerr << L"Could not create the prepainted scroll document.\n";
        DestroyWindow(window);
        return false;
    }
    SetWindowPos(window, HWND_TOPMOST, target.desktop_rect.left, target.desktop_rect.top, width, height,
                 SWP_NOACTIVATE);
    // The first ShowWindow call can be overridden by the process startup show state.
    ShowWindow(window, SW_SHOWNOACTIVATE);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    if (!IsWindowVisible(window)) {
        std::wcerr << L"Pattern window remained hidden after two ShowWindow calls.\n";
        DestroyWindow(window);
        return false;
    }
    UpdateWindow(window);
    outWindow = window;
    RECT actual{};
    if (!GetWindowRect(window, &actual) || actual.left != target.desktop_rect.left ||
        actual.top != target.desktop_rect.top || actual.right != target.desktop_rect.right ||
        actual.bottom != target.desktop_rect.bottom) {
        std::wcerr << L"Pattern window does not exactly cover the verified MttVDD output.\n";
        return false;
    }
    if (!VerifyDesktopPattern(window, 0, 40)) return false;
    return true;
}

bool SetPatternFrame(HWND window, int frameIndex) {
    g_patternFrame = frameIndex;
    if (!InvalidateRect(window, nullptr, FALSE) || !UpdateWindow(window)) return false;
    return IsWindowVisible(window) != FALSE;
}

bool PumpWindowMessages();

bool WriteBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

struct HevcSummary { bool vps = false, sps = false, pps = false, idr = false; };
HevcSummary ScanHevc(const std::vector<uint8_t>& bytes) {
    HevcSummary result{};
    for (size_t i = 0; i + 4 < bytes.size();) {
        size_t prefix = 0;
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) prefix = 3;
        else if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 0 && bytes[i + 3] == 1) prefix = 4;
        if (!prefix) { ++i; continue; }
        const size_t h = i + prefix;
        if (h + 1 < bytes.size()) {
            const uint8_t type = static_cast<uint8_t>((bytes[h] >> 1) & 0x3f);
            result.vps |= type == 32; result.sps |= type == 33; result.pps |= type == 34;
            result.idr |= type == 19 || type == 20;
        }
        i = h + 2;
    }
    return result;
}

bool VerifyLumaBars(ID3D11Device* device, ID3D11DeviceContext* context,
                    ID3D11Texture2D* p010, uint16_t width, uint16_t height, int frameIndex) {
    D3D11_TEXTURE2D_DESC desc{};
    p010->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_P010 || desc.Width != width || desc.Height != height) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &staging);
    if (FAILED(hr)) { std::cerr << "P010 staging texture creation failed: 0x" << std::hex << hr << std::dec << '\n'; return false; }
    context->CopyResource(staging.Get(), p010);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) { std::cerr << "P010 staging Map failed: 0x" << std::hex << hr << std::dec << '\n'; return false; }

    bool valid = true;
    int maxError = 0;
    const int sampleY = height / 2;
    for (size_t i = 0; i < kBars.size(); ++i) {
        const int x = static_cast<int>((static_cast<uint32_t>(2 * i + 1) * width) / (2 * kBars.size()));
        const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData) + sampleY * mapped.RowPitch);
        const int actual = row[x] >> 6;
        const double r = GetRValue(kBars[i]) / 255.0;
        const double g = GetGValue(kBars[i]) / 255.0;
        const double b = GetBValue(kBars[i]) / 255.0;
        const int expected = static_cast<int>(std::lround((16.0 + 219.0 * (0.2126 * r + 0.7152 * g + 0.0722 * b)) * 1023.0 / 255.0));
        const int error = std::abs(actual - expected);
        maxError = std::max(maxError, error);
        if (error > 55) valid = false;
    }
    const int markerX = 60 + (frameIndex * 185) % (width - 180) + 40;
    const int markerY = 190;
    const auto* markerRow = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData) + markerY * mapped.RowPitch);
    const int markerActual = markerRow[markerX] >> 6;
    const int markerExpected = static_cast<int>(std::lround((16.0 + 219.0 * (0.2126 + 0.7152 * (128.0 / 255.0))) * 1023.0 / 255.0));
    const int markerError = std::abs(markerActual - markerExpected);
    maxError = std::max(maxError, markerError);
    if (markerError > 55) valid = false;
    context->Unmap(staging.Get(), 0);
    std::cout << "captured pattern frame " << frameIndex << " max luma error=" << maxError
              << " marker=" << markerActual << '\n';
    return valid;
}

bool AcquirePatternFrame(DxgiCapture& capture, HWND window, int frameIndex, CapturedGpuFrame& frame) {
    if (!SetPatternFrame(window, frameIndex)) {
        std::cerr << "Could not update moving pattern marker for frame " << frameIndex << '\n';
        return false;
    }
    int status = 0;
    for (int attempt = 0; attempt < 80; ++attempt) {
        if (!PumpWindowMessages()) return false;
        status = capture.AcquireAndConvertFrame(100, frame);
        if (status < 0) break;
        if (status == 1 && frame.base_p010 && frame.chroma_p010 &&
            VerifyLumaBars(capture.GetDevice(), capture.GetContext(), frame.base_p010, kWidth, kHeight, frameIndex)) return true;
    }
    std::cerr << "No verified color-bar frame for moving marker index " << frameIndex << "; last capture status=" << status << '\n';
    return false;
}

bool PumpWindowMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

bool RunLive(const std::filesystem::path& outputDir) {
    SetProcessDPIAware();
    VddManager manager;
    LiveCleanup cleanup{manager};
    if (!manager.IsDriverInstalled()) { std::wcerr << L"Exact Root\\MttVDD device is not present.\n"; return false; }
    AppConfig config{};
    config.width = kWidth; config.height = kHeight; config.refresh_hz = kRefreshHz;
    config.mirror_mode = false;
    config.color_space = ColorSpace::SrgbRec709;
    MonitorTargetInfo target{};
    if (!manager.ActivateVirtualDisplay(config, target)) { std::wcerr << L"VddManager activation failed.\n"; return false; }
    const auto exactTarget = manager.FindVirtualMonitor();
    if (!target.found || !exactTarget.found || target.device_name != exactTarget.device_name ||
        target.width != kWidth || target.height != kHeight || target.refresh_hz != kRefreshHz ||
        !IsIsolatedVirtualRect(target)) {
        std::wcerr << L"MttVDD target verification failed; refusing capture/window creation.\n";
        return false;
    }
    std::wcout << L"Verified synthetic-only target: " << target.device_name << L" " << target.width << L"x" << target.height
               << L" @ " << target.refresh_hz << L" Hz; rectangle " << target.desktop_rect.left << L"," << target.desktop_rect.top
               << L" - " << target.desktop_rect.right << L"," << target.desktop_rect.bottom << L"\n";

    if (!CreateBarsWindow(target, cleanup.window)) return false;
    DxgiCapture capture;
    if (!capture.Initialize(target.device_name, kWidth, kHeight, true, config.color_space)) {
        std::wcerr << L"DxgiCapture initialization failed for the verified MttVDD output.\n";
        return false;
    }
    DualNvEncEngine encoder;
    if (!encoder.Initialize(capture.GetDevice(), kWidth, kHeight, kRefreshHz, 180000, false)) {
        std::cerr << "Single-stream NVENC initialization failed: " << encoder.LastError() << '\n';
        return false;
    }

    constexpr int kEncodedFrames = 12;
    DualEncodedResult single{};
    for (int i = 0; i < kEncodedFrames; ++i) {
        CapturedGpuFrame frame{};
        if (!AcquirePatternFrame(capture, cleanup.window, i, frame)) return false;
        DualEncodedResult packet{};
        if (!encoder.EncodeFrame(frame.base_p010, nullptr, i == 0, packet) || packet.base_bitstream.empty()) {
            std::cerr << "Single-stream EncodeFrame " << i << " failed: " << encoder.LastError() << '\n';
            return false;
        }
        if (i == 0) single.is_keyframe = packet.is_keyframe;
        single.base_bitstream.insert(single.base_bitstream.end(), packet.base_bitstream.begin(), packet.base_bitstream.end());
    }
    const HevcSummary singleNals = ScanHevc(single.base_bitstream);
    if (single.base_bitstream.empty() || !single.is_keyframe || !singleNals.idr ||
        !singleNals.vps || !singleNals.sps || !singleNals.pps) {
        std::cerr << "Single-stream output lacks expected HEVC IDR/VPS/SPS/PPS.\n";
        return false;
    }
    encoder.Shutdown();
    if (!encoder.Initialize(capture.GetDevice(), kWidth, kHeight, kRefreshHz, 180000, true)) {
        std::cerr << "Dual-stream NVENC initialization failed: " << encoder.LastError() << '\n';
        return false;
    }
    DualEncodedResult dual{};
    for (int i = 0; i < kEncodedFrames; ++i) {
        CapturedGpuFrame frame{};
        if (!AcquirePatternFrame(capture, cleanup.window, i, frame)) return false;
        DualEncodedResult packet{};
        if (!encoder.EncodeFrame(frame.base_p010, frame.chroma_p010, i == 0, packet) ||
            packet.base_bitstream.empty() || packet.chroma_bitstream.empty()) {
            std::cerr << "Dual-stream EncodeFrame " << i << " failed: " << encoder.LastError() << '\n';
            return false;
        }
        if (i == 0) dual.is_keyframe = packet.is_keyframe;
        dual.base_bitstream.insert(dual.base_bitstream.end(), packet.base_bitstream.begin(), packet.base_bitstream.end());
        dual.chroma_bitstream.insert(dual.chroma_bitstream.end(), packet.chroma_bitstream.begin(), packet.chroma_bitstream.end());
    }
    const HevcSummary baseNals = ScanHevc(dual.base_bitstream);
    const HevcSummary chromaNals = ScanHevc(dual.chroma_bitstream);
    const auto hasConfigIdr = [](const HevcSummary& n) { return n.idr && n.vps && n.sps && n.pps; };
    if (dual.base_bitstream.empty() || dual.chroma_bitstream.empty() || !dual.is_keyframe ||
        !hasConfigIdr(baseNals) || !hasConfigIdr(chromaNals)) {
        std::cerr << "Dual-stream output lacks paired HEVC IDR/VPS/SPS/PPS.\n";
        return false;
    }

    if (!outputDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(outputDir, ec);
        if (ec || !WriteBytes(outputDir / L"vdd_capture_single.hevc", single.base_bitstream) ||
            !WriteBytes(outputDir / L"vdd_capture_dual_base.hevc", dual.base_bitstream) ||
            !WriteBytes(outputDir / L"vdd_capture_dual_chroma.hevc", dual.chroma_bitstream)) {
            std::cerr << "Could not write requested synthetic HEVC elementary streams.\n";
            return false;
        }
        std::cout << "Synthetic HEVC outputs written under " << outputDir.string() << '\n';
    }
    std::cout << "Capture P010 pattern and " << kEncodedFrames << " single/dual HEVC frames encoded; bytes single/base/chroma="
              << single.base_bitstream.size() << '/' << dual.base_bitstream.size() << '/' << dual.chroma_bitstream.size() << '\n';
    encoder.Shutdown();
    capture.Shutdown();
    if (!cleanup.CloseAndRestore()) { std::wcerr << L"MttVDD topology restoration failed.\n"; return false; }
    return true;
}
bool RunMotionSample(int durationSeconds, const std::filesystem::path& reportPath) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    VddManager manager;
    auto target = manager.FindVirtualMonitor();
    if (!target.found || !IsIsolatedVirtualRect(target) || target.refresh_hz != kRefreshHz) return false;
    HWND window = nullptr;
    if (!CreateBarsWindow(target, window)) {
        if (window) DestroyWindow(window);
        DestroyScrollDocument();
        return false;
    }
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) { DestroyWindow(window); DestroyScrollDocument(); return false; }
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    int painted = 0;
    bool ok = true;
    while (Clock::now() - start < std::chrono::seconds(durationSeconds)) {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        const auto frame = static_cast<int>(us * kRefreshHz / 1000000);
        if (!PumpWindowMessages() || !SetPatternFrame(window, frame)) { ok = false; break; }
        ++painted;
        const auto next = start + std::chrono::microseconds((frame + 1LL) * 1000000 / kRefreshHz + 1);
        const auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(next - Clock::now()).count() / 100;
        if (ticks > 0) {
            LARGE_INTEGER due{};
            due.QuadPart = -ticks;
            if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) ||
                WaitForSingleObject(timer, INFINITE) != WAIT_OBJECT_0) { ok = false; break; }
        }
    }
    if (g_scrollBlitFailed) {
        std::cerr << "A synthetic scroll document paint failed.\n";
        ok = false;
    }
    const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    const double paintFps = elapsed > 0.0 ? painted / elapsed : 0.0;
    if (!reportPath.empty()) {
        std::ofstream report(reportPath, std::ios::out | std::ios::trunc);
        if (!report) {
            std::wcerr << L"Could not open motion report: " << reportPath.native() << L'\n';
            ok = false;
        } else {
            report << "painted=" << painted << " seconds=" << elapsed
                   << " paint_fps=" << paintFps << " requested_seconds=" << durationSeconds
                   << " target_refresh_hz=" << kRefreshHz
                   << " workload=" << (g_scrollMode ? "scroll" : "bars") << "\n";
            report.close();
            if (!report) {
                std::wcerr << L"Could not close motion report successfully: " << reportPath.native() << L'\n';
                ok = false;
            }
        }
    }
    std::cout << "painted=" << painted << " seconds=" << elapsed << " paint_fps=" << paintFps << '\n';
    CloseHandle(timer);
    DestroyWindow(window);
    if (!DestroyScrollDocument()) {
        std::cerr << "GDI scroll document cleanup failed.\n";
        ok = false;
    }
    return ok;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring(argv[1]) == L"--help") {
        std::wcerr << L"Usage: vdd_capture_smoke.exe --scroll [--seconds 1..300] [--report <path>]\n"
                   << L"       vdd_capture_smoke.exe --motion-only [--seconds 1..300] [--report <path>]\n"
                   << L"       vdd_capture_smoke.exe --run-live [--out <directory>]\n";
        return 0;
    }
    if (argc >= 2 && (std::wstring(argv[1]) == L"--motion-only" || std::wstring(argv[1]) == L"--scroll")) {
        g_scrollMode = std::wstring(argv[1]) == L"--scroll";
        int durationSeconds = 16;
        std::filesystem::path reportPath;
        for (int i = 2; i < argc; ++i) {
            const std::wstring option = argv[i];
            if (option == L"--seconds" && i + 1 < argc) {
                try {
                    size_t consumed = 0;
                    const int parsed = std::stoi(argv[++i], &consumed);
                    if (consumed != std::wstring(argv[i]).size() || parsed < 1 || parsed > 300) {
                        std::wcerr << L"--seconds must be an integer from 1 to 300.\n";
                        return 2;
                    }
                    durationSeconds = parsed;
                } catch (...) {
                    std::wcerr << L"--seconds must be an integer from 1 to 300.\n";
                    return 2;
                }
            } else if (option == L"--report" && i + 1 < argc) {
                reportPath = argv[++i];
                if (reportPath.empty()) {
                    std::wcerr << L"--report requires a non-empty path.\n";
                    return 2;
                }
            } else {
                std::wcerr << L"Usage: vdd_capture_smoke.exe " << (g_scrollMode ? L"--scroll" : L"--motion-only")
                           << L" [--seconds 1..300] [--report <path>]\n";
                return 2;
            }
        }
        return RunMotionSample(durationSeconds, reportPath) ? 0 : 1;
    }
    if (argc < 2 || std::wstring(argv[1]) != L"--run-live" || argc > 4) {
        std::wcerr << L"Inert by default. Usage: vdd_capture_smoke.exe --run-live [--out <directory>]\n";
        return 2;
    }
    std::filesystem::path outputDir;
    if (argc > 2) {
        if (argc != 4 || std::wstring(argv[2]) != L"--out") {
            std::wcerr << L"Expected optional --out <directory>.\n";
            return 2;
        }
        outputDir = argv[3];
    }
    const bool passed = RunLive(outputDir);
    std::wcout << (passed ? L"VDD capture-to-encode smoke PASSED.\n" : L"VDD capture-to-encode smoke FAILED.\n");
    return passed ? 0 : 1;
}
