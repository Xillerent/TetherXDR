#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "tetherxdr_protocol.h"

namespace tetherxdr {

class InputInjector {
public:
    InputInjector() = default;
    ~InputInjector();

    bool Initialize();
    void Shutdown();

    void SetTargetMonitorRect(const RECT& monitorRect);
    void InjectPenEvent(const PenEventPayload& ev);
    void InjectMouseEvent(const MouseEventPayload& event);
    bool InjectMouseRelative(const MouseRelativePayload& movement);
    uint8_t RecenterMouse();
    bool SetMouseMode(bool enabled);
    bool InjectMouseWheel(const MouseWheelPayload& wheel);
    void InjectMouseButtons(uint8_t buttons);
    void ValidateActiveInputTarget();
    void InjectTouchBatch(const std::vector<TouchPoint>& points);
    void KeepTouchAlive();

    bool IsPenDeviceReady() const { return pen_device_ != nullptr; }
    bool IsTouchDeviceReady() const { return touch_device_ != nullptr; }
    void ResetActivePointers();
    bool RecreateDevices();

private:
    HWND ForegroundZBrushWindow() const;
    bool SendAbsoluteMouseEvent(POINT screenPosition, DWORD mouseFlags);
    void ReleaseMouseButtons(); // caller holds state_mu_
    void CancelZBrushMaskStroke();
    void CancelZBrushPressureStroke();
    void ClearZBrushPressureScope();
    bool IsPointInsideWindow(HWND window, POINT screenPosition) const;
    void RefreshPenDeviceAfterZBrush();
    void TraceZBrushPressure(const std::string& event) const;
    bool SendSyntheticControl(bool down);
    void ReleaseSyntheticControl();
    void TraceZBrushMask(const char* event) const;
    void ExecuteCustomPenAction(PenActionCode action, LONG screenX, LONG screenY, bool hasPosition);
    void SendKeyChord(WORD vkModifier, WORD vkKey);
    POINT SyntheticPointerPosition(float x, float y, POINT virtualOrigin) const;
    void RecoverPenDevice();
    void RecoverTouchDevice();

    HSYNTHETICPOINTERDEVICE pen_device_ = nullptr;
    HSYNTHETICPOINTERDEVICE touch_device_ = nullptr;
    RECT target_rect_{0, 0, 2420, 1668};
    bool mouse_mode_active_ = false;
    uint8_t mouse_buttons_ = 0;
    std::atomic<bool> mouse_release_pending_{false};
    bool pen_in_contact_ = false;
    bool pen_in_range_ = false;
    bool pen_recovery_contact_pending_ = false;
    bool zbrush_mask_stroke_ = false;
    bool zbrush_mask_mode_enabled_ = false;
    bool zbrush_cleanup_pending_ = false;
    std::atomic<bool> zbrush_focus_watch_{false};
    bool zbrush_refresh_pen_pending_ = false;
    bool zbrush_mouse_down_ = false;
    bool zbrush_local_ctrl_ = false;
    bool synthetic_ctrl_down_ = false;
    HWND zbrush_mask_window_ = nullptr;
    POINT last_zbrush_screen_position_{};
    bool zbrush_pressure_scope_active_ = false;
    HWND zbrush_pressure_window_ = nullptr;
    uint16_t zbrush_pressure_strength_percent_ = kPenPressureStrengthDefault;
    uint16_t global_pressure_strength_percent_ = kPenGlobalPressureStrengthDefault;
    float zbrush_pressure_peak_raw_ = 0.0f;
    float zbrush_pressure_peak_scaled_ = 0.0f;
    std::mutex state_mu_;
    POINTER_TYPE_INFO last_pen_info_{};
    std::unordered_map<uint32_t, POINTER_TYPE_INFO> active_touch_pointers_;
    std::unordered_map<uint32_t, POINTER_TYPE_INFO> touch_recovery_pointers_;
    ULONGLONG last_pen_error_log_ms_ = 0;
    ULONGLONG last_touch_error_log_ms_ = 0;
    ULONGLONG last_touch_injection_ms_ = 0;
};

} // namespace tetherxdr
