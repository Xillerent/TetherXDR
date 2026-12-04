#include "vdd/vdd_manager.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <vector>

namespace {
struct MonitorRecord {
    std::wstring deviceName;
    RECT rect{};
};

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto* monitors = reinterpret_cast<std::vector<MonitorRecord>*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return TRUE;
    monitors->push_back({info.szDevice, info.rcMonitor});
    return TRUE;
}
}

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::vector<MonitorRecord> monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
                             reinterpret_cast<LPARAM>(&monitors)) || monitors.empty()) {
        std::cerr << "FAIL: no monitor handles available for read-only layout query\n";
        return 1;
    }

    tetherxdr::VddManager manager;
    std::vector<uint64_t> refreshTimesUs;
    refreshTimesUs.reserve(monitors.size() * 250);
    for (const auto& monitor : monitors) {
        for (int sample = 0; sample < 250; ++sample) {
            RECT cached{};
            const auto start = std::chrono::steady_clock::now();
            const bool refreshed = manager.RefreshVirtualMonitorRect(monitor.deviceName, cached);
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start).count();
            refreshTimesUs.push_back(static_cast<uint64_t>(elapsed));
            if (!refreshed || !EqualRect(&cached, &monitor.rect)) {
                std::wcerr << L"FAIL: cached GDI rectangle mismatch for " << monitor.deviceName << L'\n';
                return 1;
            }
        }
    }

    RECT missing{};
    if (manager.RefreshVirtualMonitorRect(L"\\\\.\\DISPLAY_DOES_NOT_EXIST", missing)) {
        std::cerr << "FAIL: nonexistent GDI identity unexpectedly resolved\n";
        return 1;
    }

    std::sort(refreshTimesUs.begin(), refreshTimesUs.end());
    const auto percentile = [&](size_t p) {
        return refreshTimesUs[std::min(refreshTimesUs.size() - 1,
            (refreshTimesUs.size() * p + 99) / 100 - 1)];
    };
    std::cout << "PASS: " << monitors.size()
              << " cached GDI monitor rectangles matched GetMonitorInfoW; missing identity was rejected."
              << " EnumDisplayMonitors+GetMonitorInfoW query us median=" << percentile(50)
              << " p95=" << percentile(95) << " max=" << refreshTimesUs.back()
              << " across " << refreshTimesUs.size() << " read-only lookups; no display configuration was changed.\n";
    return 0;
}
