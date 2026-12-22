#include "input/input_injector.h"
#include "core/logger.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace tetherxdr {

InputInjector::~InputInjector() {
    Shutdown();
}

bool InputInjector::Initialize() {
    Shutdown();

    pen_device_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    if (!pen_device_) {
        TXDR_LOG_WARN("CreateSyntheticPointerDevice(PT_PEN) failed err=" + std::to_string(GetLastError()) +
                      " (run self-signed UIAccess install for full Windows Ink support in elevated apps).");
    } else {
        TXDR_LOG_INFO("Windows Ink Synthetic Pen (PT_PEN) initialized (pressure + tilt + barrel roll + hover).");
    }

    touch_device_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    if (!touch_device_) {
        TXDR_LOG_WARN("CreateSyntheticPointerDevice(PT_TOUCH) failed err=" + std::to_string(GetLastError()));
    } else {
        TXDR_LOG_INFO("Windows Synthetic 10-Finger Multi-Touch (PT_TOUCH) initialized.");
    }

    return pen_device_ != nullptr || touch_device_ != nullptr;
}

void InputInjector::Shutdown() {
    ResetActivePointers();
    std::lock_guard<std::mutex> lk(state_mu_);
    mouse_mode_active_ = false;
    if (zbrush_cleanup_pending_) CancelZBrushMaskStroke();
    if (zbrush_cleanup_pending_) {
        TXDR_LOG_WARN("Shutting down with ZBrush input cleanup still pending after retry.");
    }
    if (pen_device_) {
        DestroySyntheticPointerDevice(pen_device_);
        pen_device_ = nullptr;
    }
    if (touch_device_) {
        DestroySyntheticPointerDevice(touch_device_);
        touch_device_ = nullptr;
    }
    active_touch_pointers_.clear();
    touch_recovery_pointers_.clear();
}

HWND InputInjector::ForegroundZBrushWindow() const {
    HWND window = GetForegroundWindow();
    if (!window) return nullptr;
    DWORD processId = 0;
    if (!GetWindowThreadProcessId(window, &processId) || processId == 0) return nullptr;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return nullptr;

    std::wstring imagePath(32768, L'\0');
    DWORD pathLength = static_cast<DWORD>(imagePath.size());
    const BOOL queried = QueryFullProcessImageNameW(process, 0, imagePath.data(), &pathLength);
    CloseHandle(process);
    if (!queried || pathLength == 0) return nullptr;
    imagePath.resize(pathLength);
    const size_t slash = imagePath.find_last_of(L"\\/");
    const std::wstring_view imageName(imagePath.data() + (slash == std::wstring::npos ? 0 : slash + 1),
                                      imagePath.size() - (slash == std::wstring::npos ? 0 : slash + 1));
    return CompareStringOrdinal(imageName.data(), static_cast<int>(imageName.size()),
                                L"ZBrush.exe", -1, TRUE) == CSTR_EQUAL ? window : nullptr;
}

bool InputInjector::SendAbsoluteMouseEvent(POINT screenPosition, DWORD mouseFlags) {
    const int originX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int originY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 1 || height <= 1) return false;

    INPUT events[2]{};
    events[0].type = INPUT_MOUSE;
    events[0].mi.dx = MulDiv(screenPosition.x - originX, 65535, width - 1);
    events[0].mi.dy = MulDiv(screenPosition.y - originY, 65535, height - 1);
    events[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    if (mouseFlags == 0) return SendInput(1, events, sizeof(INPUT)) == 1;
    events[1].type = INPUT_MOUSE;
    events[1].mi.dwFlags = mouseFlags;
    return SendInput(2, events, sizeof(INPUT)) == 2;
}

// Snapshot transitions stay in one SendInput batch, keeping absolute move + press atomic.
static void ApplyMouseButtons(uint8_t& held, uint8_t next, const POINT* position = nullptr) {
    INPUT events[4]{};
    uint8_t toggled[4]{};
    UINT count = 0;
    if (position) {
        const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (width <= 1 || height <= 1) return;
        INPUT& move = events[count++];
        move.type = INPUT_MOUSE;
        move.mi.dx = MulDiv(position->x - GetSystemMetrics(SM_XVIRTUALSCREEN), 65535, width - 1);
        move.mi.dy = MulDiv(position->y - GetSystemMetrics(SM_YVIRTUALSCREEN), 65535, height - 1);
        move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    }
    const uint8_t changed = held ^ next;
    const auto add = [&](DWORD flags, DWORD data, uint8_t mask) {
        toggled[count] = mask;
        INPUT& input = events[count++];
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = flags;
        input.mi.mouseData = data;
    };
    DWORD primary = 0;
    if (changed & 1) primary |= (next & 1) ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    if (changed & 2) primary |= (next & 2) ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    if (changed & 4) primary |= (next & 4) ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    if (primary) add(primary, 0, changed & 7);
    if (changed & 8) add((next & 8) ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON1, 8);
    if (changed & 16) add((next & 16) ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, XBUTTON2, 16);
    if (!count) return;
    const UINT sent = SendInput(count, events, sizeof(INPUT));
    if (sent < count && changed) {
        static thread_local ULONGLONG lastWarning = 0;
        const auto now = GetTickCount64();
        if (!lastWarning || now - lastWarning >= 5000) {
            TXDR_LOG_WARN("Windows did not apply the complete remote mouse button update.");
            lastWarning = now;
        }
    }
    for (UINT i = 0; i < sent; ++i) held ^= toggled[i];
}

void InputInjector::InjectMouseEvent(const MouseEventPayload& event) {
    if (!std::isfinite(event.x) || !std::isfinite(event.y) ||
        event.x < 0 || event.x > 1 || event.y < 0 || event.y > 1 || event.buttons > kMouseButtonMask) return;
    std::lock_guard<std::mutex> lock(state_mu_);
    if (mouse_release_pending_.load()) {
        ReleaseMouseButtons();
        if (mouse_release_pending_.load()) return;
    }
    const POINT screen = SyntheticPointerPosition(event.x, event.y, POINT{0, 0});
    ApplyMouseButtons(mouse_buttons_, event.buttons, &screen);
    if (event.buttons == 0 && mouse_buttons_ != 0) mouse_release_pending_.store(true);
}

void InputInjector::InjectMouseButtons(uint8_t buttons) {
    if (buttons > kMouseButtonMask) return;
    std::lock_guard<std::mutex> lock(state_mu_);
    if (mouse_release_pending_.load()) {
        ReleaseMouseButtons();
        if (mouse_release_pending_.load()) return;
    }
    ApplyMouseButtons(mouse_buttons_, buttons);
    if (buttons == 0 && mouse_buttons_ != 0) mouse_release_pending_.store(true);
}

bool InputInjector::InjectMouseRelative(const MouseRelativePayload& movement) {
    if (movement.dx == 0 && movement.dy == 0) return false;
    std::lock_guard<std::mutex> lock(state_mu_);
    if (mouse_mode_active_) {
        POINT current{};
        if (!GetCursorPos(&current)) return false;
        const LONG x = static_cast<LONG>(std::clamp<int64_t>(static_cast<int64_t>(current.x) + movement.dx,
            target_rect_.left, static_cast<int64_t>(target_rect_.right) - 1));
        const LONG y = static_cast<LONG>(std::clamp<int64_t>(static_cast<int64_t>(current.y) + movement.dy,
            target_rect_.top, static_cast<int64_t>(target_rect_.bottom) - 1));
        return SetCursorPos(x, y) != FALSE;
    }
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = movement.dx;
    input.mi.dy = movement.dy;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool InputInjector::SetMouseMode(bool enabled) {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (!enabled) {
        mouse_mode_active_ = false;
        return true;
    }
    if (mouse_mode_active_) return true;
    POINT current{};
    if (!GetCursorPos(&current)) return false;
    if (current.x < target_rect_.left || current.x >= target_rect_.right ||
        current.y < target_rect_.top || current.y >= target_rect_.bottom) {
        const LONG centerX = target_rect_.left + (target_rect_.right - target_rect_.left) / 2;
        const LONG centerY = target_rect_.top + (target_rect_.bottom - target_rect_.top) / 2;
        if (!SetCursorPos(centerX, centerY)) return false;
    }
    mouse_mode_active_ = true;
    return true;
}

uint8_t InputInjector::RecenterMouse() {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (!mouse_mode_active_ || IsRectEmpty(&target_rect_)) return 1;
    ReleaseMouseButtons();
    const LONG x = target_rect_.left + (target_rect_.right - target_rect_.left) / 2;
    const LONG y = target_rect_.top + (target_rect_.bottom - target_rect_.top) / 2;
    if (!SetCursorPos(x, y)) return 2;
    // A touch or pen can suppress the system cursor. An actual mouse motion
    // restores the input modality without changing another app's ShowCursor count.
    SendAbsoluteMouseEvent({x, y}, 0);
    POINT actual{};
    if (!GetCursorPos(&actual) || actual.x != x || actual.y != y) {
        if (!SetCursorPos(x, y) || !GetCursorPos(&actual) || actual.x != x || actual.y != y) return 2;
    }
    CURSORINFO ci{sizeof(CURSORINFO)};
    return GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) ? 0 : 3;
}

bool InputInjector::InjectMouseWheel(const MouseWheelPayload& wheel) {
    if (wheel.delta == 0) return false;
    std::lock_guard<std::mutex> lock(state_mu_);
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.mouseData = static_cast<DWORD>(static_cast<int32_t>(wheel.delta));
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

void InputInjector::ReleaseMouseButtons() {
    ApplyMouseButtons(mouse_buttons_, 0);
    // A failed SendInput must not leave the host believing the button is held
    // indefinitely when the peer has already disconnected or stopped sending.
    mouse_release_pending_.store(mouse_buttons_ != 0);
}

bool InputInjector::SendSyntheticControl(bool down) {
    if (down == synthetic_ctrl_down_) return true;
    INPUT event{};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = VK_LCONTROL;
    event.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    if (SendInput(1, &event, sizeof(event)) != 1) return false;
    synthetic_ctrl_down_ = down;
    return true;
}

void InputInjector::ReleaseSyntheticControl() {
    if (synthetic_ctrl_down_ && !SendSyntheticControl(false)) {
        TXDR_LOG_WARN("Could not release the iPad-synthesized Ctrl modifier; another cleanup event will retry.");
    }
}

void InputInjector::TraceZBrushMask(const char* event) const {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", enabled, _countof(enabled)) != 0) {
        TXDR_LOG_INFO(std::string("[input] ZBrush Ctrl+Pencil mask: ") + event);
    }
}

void InputInjector::CancelZBrushMaskStroke() {
    if (zbrush_mask_stroke_ || zbrush_mouse_down_) zbrush_refresh_pen_pending_ = true;
    if (zbrush_mouse_down_) {
        INPUT up{};
        up.type = INPUT_MOUSE;
        up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        // Deliver a real global button-up without moving the cursor. If ZBrush
        // retained mouse capture, Windows routes it there even after focus shifts.
        if (SendInput(1, &up, sizeof(up)) == 1) zbrush_mouse_down_ = false;
    }
    // Keep iPad Ctrl held until the paired mouse-up is actually delivered; this
    // preserves the window owner and permits the periodic validator to retry.
    if (!zbrush_mouse_down_) ReleaseSyntheticControl();
    zbrush_cleanup_pending_ = zbrush_mouse_down_ || synthetic_ctrl_down_;
    if (zbrush_mask_stroke_ && !zbrush_cleanup_pending_)
        TraceZBrushMask("stroke canceled/ended; compatibility state released");
    zbrush_mask_stroke_ = false;
    if (!zbrush_cleanup_pending_) {
        zbrush_local_ctrl_ = false;
        zbrush_mask_window_ = nullptr;
        RefreshPenDeviceAfterZBrush();
    }
    zbrush_focus_watch_.store(zbrush_mask_stroke_ || zbrush_cleanup_pending_ || zbrush_pressure_scope_active_,
                              std::memory_order_release);
}

bool InputInjector::IsPointInsideWindow(HWND window, POINT screenPosition) const {
    if (!window || GetForegroundWindow() != window) return false;
    POINT clientPosition = screenPosition;
    RECT clientRect{};
    if (!ScreenToClient(window, &clientPosition) || !GetClientRect(window, &clientRect) ||
        !PtInRect(&clientRect, clientPosition)) return false;
    const HWND hit = WindowFromPoint(screenPosition);
    return hit && GetAncestor(hit, GA_ROOT) == window;
}

void InputInjector::TraceZBrushPressure(const std::string& event) const {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", enabled, _countof(enabled)) != 0) {
        TXDR_LOG_INFO(std::string("[input] ZBrush pressure: ") + event);
    }
}

void InputInjector::ClearZBrushPressureScope() {
    zbrush_pressure_scope_active_ = false;
    zbrush_pressure_window_ = nullptr;
    zbrush_pressure_strength_percent_ = kPenPressureStrengthDefault;
    zbrush_pressure_peak_raw_ = 0.0f;
    zbrush_pressure_peak_scaled_ = 0.0f;
    zbrush_focus_watch_.store(zbrush_mask_stroke_ || zbrush_cleanup_pending_, std::memory_order_release);
}

void InputInjector::CancelZBrushPressureStroke() {
    if (!zbrush_pressure_scope_active_) return;
    if (pen_device_ && pen_in_contact_) {
        POINTER_TYPE_INFO canceled = last_pen_info_;
        canceled.type = PT_PEN;
        canceled.penInfo.pointerInfo.pointerType = PT_PEN;
        canceled.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
        if (!InjectSyntheticPointerInput(pen_device_, &canceled, 1)) {
            TXDR_LOG_WARN("Could not cancel the scoped ZBrush pressure stroke; recreating PT_PEN.");
            ClearZBrushPressureScope();
            RecoverPenDevice();
            return;
        }
        last_pen_info_ = canceled;
    }
    pen_in_contact_ = false;
    pen_in_range_ = false;
    pen_recovery_contact_pending_ = false;
    TraceZBrushPressure("scoped stroke canceled after focus/target change peak_raw=" +
        std::to_string(zbrush_pressure_peak_raw_) + " peak_injected=" +
        std::to_string(zbrush_pressure_peak_scaled_));
    ClearZBrushPressureScope();
}

void InputInjector::RefreshPenDeviceAfterZBrush() {
    if (!zbrush_refresh_pen_pending_ || zbrush_cleanup_pending_) return;
    zbrush_refresh_pen_pending_ = false;
    if (pen_device_) DestroySyntheticPointerDevice(pen_device_);
    pen_device_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    pen_in_contact_ = false;
    pen_in_range_ = false;
    last_pen_info_ = {};
    if (pen_device_) {
        TraceZBrushMask("native PT_PEN device refreshed after compatibility drag");
    } else {
        TXDR_LOG_WARN("Could not recreate PT_PEN after ZBrush mouse compatibility; the next native event will retry.");
    }
}

void InputInjector::ValidateActiveInputTarget() {
    if (mouse_release_pending_.load()) {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (mouse_release_pending_.load()) ReleaseMouseButtons();
    }
    if (!zbrush_focus_watch_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(state_mu_);
    if (zbrush_cleanup_pending_) {
        CancelZBrushMaskStroke();
    }
    if (zbrush_pressure_scope_active_ && GetForegroundWindow() != zbrush_pressure_window_) {
        CancelZBrushPressureStroke();
    }
    if (zbrush_mask_stroke_ && GetForegroundWindow() != zbrush_mask_window_) {
        CancelZBrushMaskStroke();
    }
}

void InputInjector::ResetActivePointers() {
    std::lock_guard<std::mutex> lk(state_mu_);
    ReleaseMouseButtons();
    if (pen_device_ && (pen_in_contact_ || pen_in_range_)) {
        POINTER_TYPE_INFO info = last_pen_info_;
        info.type = PT_PEN;
        info.penInfo.pointerInfo.pointerType = PT_PEN;
        info.penInfo.pointerInfo.pointerFlags = pen_in_contact_
            ? POINTER_FLAG_UP | POINTER_FLAG_CANCELED
            : POINTER_FLAG_UPDATE;
        if (!InjectSyntheticPointerInput(pen_device_, &info, 1)) {
            const DWORD error = GetLastError();
            TXDR_LOG_WARN("Failed to release synthetic pen on input reset err=" + std::to_string(error) + "; recreating device");
            RecoverPenDevice();
        }
    }
    pen_in_contact_ = false;
    pen_in_range_ = false;
    pen_recovery_contact_pending_ = false;
    last_pen_info_ = {};

    if (touch_device_ && !active_touch_pointers_.empty()) {
        std::vector<POINTER_TYPE_INFO> cancel;
        cancel.reserve(active_touch_pointers_.size());
        for (auto& [pointerId, info] : active_touch_pointers_) {
            info.touchInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
            cancel.push_back(info);
        }
        std::sort(cancel.begin(), cancel.end(), [](const auto& a, const auto& b) {
            return a.touchInfo.pointerInfo.pointerId < b.touchInfo.pointerInfo.pointerId;
        });
        if (!InjectSyntheticPointerInput(touch_device_, cancel.data(), static_cast<UINT32>(cancel.size()))) {
            const DWORD error = GetLastError();
            TXDR_LOG_WARN("Failed to release synthetic touch contacts on input reset err=" + std::to_string(error) + "; recreating device");
            RecoverTouchDevice();
        }
    }
    active_touch_pointers_.clear();
    touch_recovery_pointers_.clear();
    CancelZBrushMaskStroke();
    CancelZBrushPressureStroke();
    if (zbrush_mask_mode_enabled_) TraceZBrushMask("mode cleared by input reset");
    zbrush_mask_mode_enabled_ = false;
}

bool InputInjector::RecreateDevices() {
    std::lock_guard<std::mutex> lk(state_mu_);
    ReleaseMouseButtons();
    CancelZBrushMaskStroke();
    CancelZBrushPressureStroke();
    if (zbrush_cleanup_pending_) {
        TXDR_LOG_WARN("Deferring PT_PEN recreation until ZBrush mouse/Control cleanup succeeds.");
        RecoverTouchDevice();
        return false;
    }
    RecoverPenDevice();
    RecoverTouchDevice();
    return pen_device_ && touch_device_;
}

// Destroying a synthetic device discards its OS-side pointer lifecycle. Rebuild
// only the failed device so one rejected frame cannot strand all future input.
void InputInjector::RecoverPenDevice() {
    ClearZBrushPressureScope();
    if (zbrush_mask_stroke_ || zbrush_cleanup_pending_ || zbrush_refresh_pen_pending_) {
        CancelZBrushMaskStroke();
        return; // Cancellation refreshes PT_PEN after all compatibility state is released.
    }
    if (pen_device_) DestroySyntheticPointerDevice(pen_device_);
    pen_device_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    pen_in_contact_ = false;
    pen_in_range_ = false;
    pen_recovery_contact_pending_ = false;
    last_pen_info_ = {};
}

void InputInjector::RecoverTouchDevice() {
    if (touch_device_) DestroySyntheticPointerDevice(touch_device_);
    touch_device_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    active_touch_pointers_.clear();
    touch_recovery_pointers_.clear();
}

void InputInjector::SetTargetMonitorRect(const RECT& monitorRect) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (monitorRect.right <= monitorRect.left || monitorRect.bottom <= monitorRect.top ||
        EqualRect(&target_rect_, &monitorRect)) return;
    const bool keepMouseMode = mouse_mode_active_;
    // An in-flight pointer was created on the old rectangle. End that lifecycle
    // before any Windows events can use coordinates from the new rectangle.
    ReleaseMouseButtons();
    CancelZBrushMaskStroke();
    CancelZBrushPressureStroke();
    if (pen_in_range_) RecoverPenDevice();
    if (!active_touch_pointers_.empty()) RecoverTouchDevice();
    touch_recovery_pointers_.clear();
    target_rect_ = monitorRect;
    if (keepMouseMode) {
        POINT current{};
        if (GetCursorPos(&current)) {
            const LONG x = std::clamp(current.x, target_rect_.left, target_rect_.right - 1);
            const LONG y = std::clamp(current.y, target_rect_.top, target_rect_.bottom - 1);
            if (x != current.x || y != current.y) SetCursorPos(x, y);
        }
    }
}

POINT InputInjector::SyntheticPointerPosition(float x, float y, POINT virtualOrigin) const {
    const auto px = target_rect_.left + std::lround(x * (target_rect_.right - target_rect_.left - 1));
    const auto py = target_rect_.top + std::lround(y * (target_rect_.bottom - target_rect_.top - 1));
    // Monitor rectangles use desktop coordinates. Synthetic pointer positions
    // are relative to the virtual desktop's upper-left corner.
    return {px - virtualOrigin.x, py - virtualOrigin.y};
}

void InputInjector::SendKeyChord(WORD vkModifier, WORD vkKey) {
    INPUT inputs[4]{};
    int n = 0;
    if (vkModifier != 0) {
        inputs[n].type = INPUT_KEYBOARD;
        inputs[n].ki.wVk = vkModifier;
        ++n;
    }
    inputs[n].type = INPUT_KEYBOARD;
    inputs[n].ki.wVk = vkKey;
    ++n;

    inputs[n].type = INPUT_KEYBOARD;
    inputs[n].ki.wVk = vkKey;
    inputs[n].ki.dwFlags = KEYEVENTF_KEYUP;
    ++n;

    if (vkModifier != 0) {
        inputs[n].type = INPUT_KEYBOARD;
        inputs[n].ki.wVk = vkModifier;
        inputs[n].ki.dwFlags = KEYEVENTF_KEYUP;
        ++n;
    }
    SendInput(static_cast<UINT>(n), inputs, sizeof(INPUT));
}

void InputInjector::ExecuteCustomPenAction(PenActionCode action, LONG screenX, LONG screenY, bool hasPosition) {
    switch (action) {
    case PenActionCode::RightClick: {
        if (hasPosition) {
            SetCursorPos(screenX, screenY);
        }
        INPUT in[2]{};
        in[0].type = INPUT_MOUSE;
        in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
        in[1].type = INPUT_MOUSE;
        in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
        SendInput(2, in, sizeof(INPUT));
        break;
    }
    case PenActionCode::Undo:
        SendKeyChord(VK_CONTROL, 'Z');
        break;
    case PenActionCode::Redo:
        SendKeyChord(VK_CONTROL, 'Y');
        break;
    case PenActionCode::Eyedropper:
        SendKeyChord(0, 'I');
        break;
    case PenActionCode::ToggleEraser:
    case PenActionCode::None:
    default:
        break;
    }
}

void InputInjector::InjectPenEvent(const PenEventPayload& ev) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (zbrush_cleanup_pending_) {
        CancelZBrushMaskStroke();
        if (zbrush_cleanup_pending_) return;
    }
    if (!std::isfinite(ev.norm_x) || !std::isfinite(ev.norm_y) || !std::isfinite(ev.pressure) ||
        !std::isfinite(ev.tilt_x_deg) || !std::isfinite(ev.tilt_y_deg) ||
        !std::isfinite(ev.roll_deg) || !std::isfinite(ev.hover_z)) return;
    if (ev.action_code != static_cast<uint32_t>(PenActionCode::None)) {
        LONG cx = -1, cy = -1;
        if (ev.norm_x >= 0.0f && ev.norm_y >= 0.0f) {
            cx = target_rect_.left + static_cast<LONG>(ev.norm_x * (target_rect_.right - target_rect_.left));
            cy = target_rect_.top + static_cast<LONG>(ev.norm_y * (target_rect_.bottom - target_rect_.top));
        }
        const bool positioned = ev.norm_x >= 0 && ev.norm_y >= 0 && !IsRectEmpty(&target_rect_);
        if (positioned) {
            cx = std::clamp(cx, target_rect_.left, target_rect_.right - 1);
            cy = std::clamp(cy, target_rect_.top, target_rect_.bottom - 1);
        }
        ExecuteCustomPenAction(static_cast<PenActionCode>(ev.action_code), cx, cy, positioned);
    }
    // Squeeze and double-tap carry sentinel coordinates even when mapped to
    // None. They must not place a hovering pen at the display origin.
    if (ev.norm_x < 0.0f || ev.norm_y < 0.0f) return;

    if (!pen_device_) pen_device_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    if (!pen_device_) return;

    float nx = std::clamp(ev.norm_x, 0.0f, 1.0f);
    float ny = std::clamp(ev.norm_y, 0.0f, 1.0f);
    const POINT virtualOrigin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
    const auto position = SyntheticPointerPosition(nx, ny, virtualOrigin);

    POINTER_TYPE_INFO info{};
    info.type = PT_PEN;
    auto& pen = info.penInfo;
    pen.pointerInfo.pointerType = PT_PEN;
    pen.pointerInfo.pointerId = 1;
    pen.pointerInfo.ptPixelLocation = position;

    if (ev.state > static_cast<uint16_t>(PenEventState::Leave)) return;
    auto state = static_cast<PenEventState>(ev.state);
    // Keep the local lifecycle in sync with the OS: failed injections must not
    // make a later UPDATE/UP look like it belongs to a pointer Windows never saw.
    const bool resumePointer = pen_recovery_contact_pending_ && state == PenEventState::Move;
    const bool newPointer = resumePointer || (!pen_in_range_ && (state == PenEventState::Hover || state == PenEventState::Down));
    if (pen_recovery_contact_pending_ && !resumePointer) pen_recovery_contact_pending_ = false;
    if (!zbrush_mask_stroke_ &&
        ((pen_in_contact_ && (state == PenEventState::Hover || state == PenEventState::Leave ||
                             state == PenEventState::Down)) ||
         (!pen_in_contact_ && !resumePointer && (state == PenEventState::Move || state == PenEventState::Up ||
                              state == PenEventState::Cancel)) ||
         (state == PenEventState::Leave && !pen_in_range_))) return;
    const POINT screenPosition{position.x + virtualOrigin.x, position.y + virtualOrigin.y};
    const bool maskModeEnabled = (ev.reserved & kPenModifierZBrushMaskEnabled) != 0;
    const bool ipadCtrl = (ev.reserved & kPenModifierCtrl) != 0;
    if (maskModeEnabled != zbrush_mask_mode_enabled_) {
        zbrush_mask_mode_enabled_ = maskModeEnabled;
        TraceZBrushMask(maskModeEnabled ? "mode enabled" : "mode disabled");
    }
    const bool windowsCtrl = maskModeEnabled && (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

    if (zbrush_mask_stroke_) {
        if (!maskModeEnabled || GetForegroundWindow() != zbrush_mask_window_) {
            CancelZBrushMaskStroke();
            return;
        }
        if (!IsPointInsideWindow(zbrush_mask_window_, screenPosition)) {
            CancelZBrushMaskStroke();
            return;
        }
        if (state == PenEventState::Move) {
            if (zbrush_local_ctrl_ && !windowsCtrl && !ipadCtrl) {
                CancelZBrushMaskStroke();
                return;
            }
            if (ipadCtrl && !windowsCtrl && !synthetic_ctrl_down_ && !SendSyntheticControl(true)) {
                CancelZBrushMaskStroke();
                return;
            }
            if (!SendAbsoluteMouseEvent(screenPosition, 0)) {
                CancelZBrushMaskStroke();
                return;
            }
            last_zbrush_screen_position_ = screenPosition;
            return;
        }
        if (state == PenEventState::Up) {
            if ((ipadCtrl || zbrush_local_ctrl_) && !windowsCtrl && !synthetic_ctrl_down_)
                SendSyntheticControl(true);
            if (!SendAbsoluteMouseEvent(screenPosition, MOUSEEVENTF_LEFTUP)) {
                CancelZBrushMaskStroke();
                return;
            }
            zbrush_mouse_down_ = false;
            last_zbrush_screen_position_ = screenPosition;
            zbrush_refresh_pen_pending_ = true;
            CancelZBrushMaskStroke();
            return;
        }
        if (state == PenEventState::Cancel || state == PenEventState::Leave || state == PenEventState::Down) {
            CancelZBrushMaskStroke();
            return;
        }
    } else if (state == PenEventState::Down && maskModeEnabled) {
        HWND zbrushWindow = ForegroundZBrushWindow();
        if (zbrushWindow && (ipadCtrl || windowsCtrl)) {
            const bool insideWindow = IsPointInsideWindow(zbrushWindow, screenPosition);
            const bool physicalMouseDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            if (!insideWindow || physicalMouseDown) {
                TraceZBrushMask("compatibility stroke suppressed outside ZBrush client or during physical mouse input");
                return; // Never forward a Ctrl stroke into an adjacent application.
            }
            if (pen_in_range_ && pen_device_) {
                POINTER_TYPE_INFO leave = last_pen_info_;
                leave.type = PT_PEN;
                leave.penInfo.pointerInfo.pointerType = PT_PEN;
                leave.penInfo.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE;
                if (!InjectSyntheticPointerInput(pen_device_, &leave, 1)) RecoverPenDevice();
                pen_in_range_ = false;
                pen_in_contact_ = false;
            }
            zbrush_refresh_pen_pending_ = true;
            if (ipadCtrl && !windowsCtrl && !SendSyntheticControl(true)) {
                TraceZBrushMask("could not synthesize iPad Control; stroke suppressed");
                CancelZBrushMaskStroke();
                return;
            }
            if (GetForegroundWindow() != zbrushWindow ||
                !SendAbsoluteMouseEvent(screenPosition, MOUSEEVENTF_LEFTDOWN)) {
                ReleaseSyntheticControl();
                zbrush_cleanup_pending_ = synthetic_ctrl_down_;
                zbrush_focus_watch_.store(zbrush_cleanup_pending_, std::memory_order_release);
                if (zbrush_cleanup_pending_) zbrush_mask_window_ = zbrushWindow;
                TraceZBrushMask("mouse drag start failed or ZBrush lost foreground; stroke suppressed");
                if (!zbrush_cleanup_pending_) CancelZBrushMaskStroke();
                return;
            }
            zbrush_mask_stroke_ = true;
            zbrush_focus_watch_.store(true, std::memory_order_release);
            zbrush_cleanup_pending_ = false;
            zbrush_mouse_down_ = true;
            zbrush_local_ctrl_ = windowsCtrl;
            zbrush_mask_window_ = zbrushWindow;
            last_zbrush_screen_position_ = screenPosition;
            TraceZBrushMask(ipadCtrl ? "iPad Ctrl mask stroke started" : "Windows Ctrl mask stroke started");
            return;
        }
    }

    if (state == PenEventState::Down) {
        ClearZBrushPressureScope();
        global_pressure_strength_percent_ = DecodePenGlobalPressureStrengthPercent(ev.reserved);
        const uint16_t requestedStrength = DecodePenPressureStrengthPercent(ev.reserved);
        // Default strength takes the exact existing path without a process/window query.
        if (requestedStrength != kPenPressureStrengthDefault) {
            const HWND targetWindow = ForegroundZBrushWindow();
            if (targetWindow && IsPointInsideWindow(targetWindow, screenPosition)) {
                zbrush_pressure_scope_active_ = true;
                zbrush_pressure_window_ = targetWindow;
                zbrush_pressure_strength_percent_ = requestedStrength;
                zbrush_focus_watch_.store(true, std::memory_order_release);
            }
        }
    } else if (zbrush_pressure_scope_active_ &&
               !IsPointInsideWindow(zbrush_pressure_window_, screenPosition)) {
        CancelZBrushPressureStroke();
        return;
    }

    const float globalPressureGain = static_cast<float>(global_pressure_strength_percent_) / 100.0f;
    const float zbrushPressureGain = zbrush_pressure_scope_active_
        ? static_cast<float>(zbrush_pressure_strength_percent_) / 100.0f : 1.0f;
    const float pressureGain = globalPressureGain * zbrushPressureGain;
    const float scaledPressure = std::clamp(ev.pressure * pressureGain, 0.0f, 1.0f);
    POINTER_FLAGS flags = POINTER_FLAG_NONE;
    switch (state) {
    case PenEventState::Hover:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE;
        break;
    case PenEventState::Down:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
        break;
    case PenEventState::Move:
        flags = resumePointer
            ? POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN
            : POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
        break;
    case PenEventState::Up:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_UP;
        break;
    case PenEventState::Cancel:
        flags = POINTER_FLAG_CANCELED | POINTER_FLAG_UP;
        break;
    case PenEventState::Leave:
        flags = POINTER_FLAG_UPDATE; // Clears INRANGE cleanly
        break;
    }
    if (newPointer) flags |= POINTER_FLAG_NEW;
    pen.pointerInfo.pointerFlags = flags;
    if (state == PenEventState::Leave || state == PenEventState::Cancel) {
        pen.pointerInfo.ptPixelLocation = last_pen_info_.penInfo.pointerInfo.ptPixelLocation;
    }

    pen.penFlags = PEN_FLAG_NONE;
    if (ev.buttons & kPenFlagEraser) {
        pen.penFlags |= (PEN_FLAG_ERASER | PEN_FLAG_INVERTED);
    }
    if (ev.buttons & kPenFlagBarrel) {
        pen.penFlags |= PEN_FLAG_BARREL;
    }

    pen.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION;
    pen.pressure = static_cast<UINT32>(scaledPressure * 1024.0f);
    pen.tiltX = static_cast<INT32>(std::clamp(ev.tilt_x_deg, -90.0f, 90.0f));
    pen.tiltY = static_cast<INT32>(std::clamp(ev.tilt_y_deg, -90.0f, 90.0f));
    int rot = static_cast<int>(std::lround(ev.roll_deg)) % 360;
    if (rot < 0) rot += 360;
    pen.rotation = static_cast<UINT32>(rot);

    if (!InjectSyntheticPointerInput(pen_device_, &info, 1)) {
        const DWORD error = GetLastError();
        const bool resumeContact = state == PenEventState::Down ||
            ((pen_in_contact_ || resumePointer) && state == PenEventState::Move);
        const ULONGLONG now = GetTickCount64();
        if (now - last_pen_error_log_ms_ >= 5000) {
            last_pen_error_log_ms_ = now;
            std::ostringstream detail;
            detail << "InjectSyntheticPointerInput(PT_PEN) failed err=" << error
                   << " state=" << static_cast<unsigned>(state) << " flags=0x" << std::hex << flags << std::dec
                   << " xy=" << pen.pointerInfo.ptPixelLocation.x << "," << pen.pointerInfo.ptPixelLocation.y
                   << " pressure=" << pen.pressure
                   << " contact=" << pen_in_contact_ << " range=" << pen_in_range_;
            TXDR_LOG_WARN(detail.str());
        }
        RecoverPenDevice();
        pen_recovery_contact_pending_ = resumeContact;
        return;
    }

    last_pen_info_ = info;
    pen_recovery_contact_pending_ = false;
    if (zbrush_pressure_scope_active_) {
        zbrush_pressure_peak_raw_ = std::max(zbrush_pressure_peak_raw_, ev.pressure);
        zbrush_pressure_peak_scaled_ = std::max(zbrush_pressure_peak_scaled_, scaledPressure);
        if (state == PenEventState::Down) {
            TraceZBrushPressure("stroke start strength=" + std::to_string(zbrush_pressure_strength_percent_) +
                "% raw=" + std::to_string(ev.pressure) + " injected=" + std::to_string(scaledPressure));
        }
    }
    switch (state) {
    case PenEventState::Hover: pen_in_range_ = true; pen_in_contact_ = false; break;
    case PenEventState::Down:
    case PenEventState::Move: pen_in_range_ = true; pen_in_contact_ = true; break;
    case PenEventState::Up: pen_in_range_ = true; pen_in_contact_ = false; break;
    case PenEventState::Cancel:
    case PenEventState::Leave: pen_in_range_ = false; pen_in_contact_ = false; break;
    }
    if (state == PenEventState::Up) {
        if (zbrush_pressure_scope_active_) {
            TraceZBrushPressure("stroke complete peak_raw=" + std::to_string(zbrush_pressure_peak_raw_) +
                " peak_injected=" + std::to_string(zbrush_pressure_peak_scaled_));
        }
        ClearZBrushPressureScope();
    } else if (state == PenEventState::Cancel || state == PenEventState::Leave) {
        ClearZBrushPressureScope();
    }
}

void InputInjector::InjectTouchBatch(const std::vector<TouchPoint>& points) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (points.empty()) return;
    if (!touch_device_) touch_device_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    if (!touch_device_) return;

    const auto previouslyActive = active_touch_pointers_;
    const POINT virtualOrigin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
    std::vector<POINTER_TYPE_INFO> ended;
    std::unordered_set<uint32_t> updatedIds;
    std::unordered_set<uint32_t> endedIds;
    std::unordered_map<uint32_t, POINTER_TYPE_INFO> downAttempts;
    ended.reserve(std::min<size_t>(points.size(), 10));
    updatedIds.reserve(std::min<size_t>(points.size(), 10));

    for (size_t i = 0; i < points.size() && i < 10; ++i) {
        const auto& pt = points[i];
        if (pt.pointer_id == 0 || pt.state < 1 || pt.state > 4) continue;
        if (!std::isfinite(pt.norm_x) || !std::isfinite(pt.norm_y) ||
            !std::isfinite(pt.radius_x) || !std::isfinite(pt.radius_y) || !std::isfinite(pt.pressure)) continue;
        float nx = std::clamp(pt.norm_x, 0.0f, 1.0f);
        float ny = std::clamp(pt.norm_y, 0.0f, 1.0f);
        const auto position = SyntheticPointerPosition(nx, ny, virtualOrigin);

        POINTER_TYPE_INFO info{};
        info.type = PT_TOUCH;
        auto& t = info.touchInfo;
        t.pointerInfo.pointerType = PT_TOUCH;
        t.pointerInfo.pointerId = pt.pointer_id;
        t.pointerInfo.ptPixelLocation = position;

        const bool newPointer = !active_touch_pointers_.contains(pt.pointer_id);
        const auto recovering = touch_recovery_pointers_.find(pt.pointer_id);
        const bool resumePointer = recovering != touch_recovery_pointers_.end() && (pt.state == 1 || pt.state == 2);
        if (recovering != touch_recovery_pointers_.end() && (pt.state == 3 || pt.state == 4)) {
            touch_recovery_pointers_.erase(recovering);
            continue;
        }
        if (newPointer && pt.state != 1 && !resumePointer) continue;
        if (newPointer && active_touch_pointers_.size() >= 10) continue;
        switch (pt.state) {
        case 1:
            t.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
            if (newPointer || resumePointer) t.pointerInfo.pointerFlags |= POINTER_FLAG_NEW;
            break;
        case 2:
            t.pointerInfo.pointerFlags = resumePointer
                ? POINTER_FLAG_DOWN | POINTER_FLAG_NEW | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT
                : POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
            break;
        case 3: t.pointerInfo.pointerFlags = POINTER_FLAG_UP; break;
        default: t.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED; break;
        }

        t.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
        const LONG width = target_rect_.right - target_rect_.left;
        const LONG height = target_rect_.bottom - target_rect_.top;
        LONG rx = std::max<LONG>(2, static_cast<LONG>(std::lround(std::clamp(pt.radius_x, 0.0f, static_cast<float>(width)))));
        LONG ry = std::max<LONG>(2, static_cast<LONG>(std::lround(std::clamp(pt.radius_y, 0.0f, static_cast<float>(height)))));
        t.rcContact = {
            std::max(target_rect_.left - virtualOrigin.x, position.x - rx),
            std::max(target_rect_.top - virtualOrigin.y, position.y - ry),
            std::min(target_rect_.right - virtualOrigin.x, position.x + rx),
            std::min(target_rect_.bottom - virtualOrigin.y, position.y + ry)
        };
        // The documented touch injection contract requires UP at the last
        // successful UPDATE coordinate. Keep this invariant for synthetic touch too.
        if ((pt.state == 3 || pt.state == 4) && !newPointer) {
            const auto previous = active_touch_pointers_.find(pt.pointer_id);
            if (previous != active_touch_pointers_.end()) {
                t.pointerInfo.ptPixelLocation = previous->second.touchInfo.pointerInfo.ptPixelLocation;
                t.rcContact = previous->second.touchInfo.rcContact;
            }
        }
        t.pressure = static_cast<UINT32>(std::clamp(pt.pressure, 0.0f, 1.0f) * 1024.0f);
        updatedIds.insert(pt.pointer_id);
        if (pt.state == 1) downAttempts[pt.pointer_id] = info;
        if (pt.state == 3 || pt.state == 4) {
            ended.push_back(info);
            active_touch_pointers_.erase(pt.pointer_id);
            endedIds.insert(pt.pointer_id);
        } else {
            active_touch_pointers_[pt.pointer_id] = info;
        }
    }

    if (updatedIds.empty()) return;

    std::vector<POINTER_TYPE_INFO> batch;
    batch.reserve(std::min<size_t>(active_touch_pointers_.size() + ended.size(), 10));
    for (const auto& [pointerId, active] : active_touch_pointers_) {
        POINTER_TYPE_INFO frameInfo = active;
        if (!updatedIds.contains(pointerId)) {
            frameInfo.touchInfo.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        }
        batch.push_back(frameInfo);
    }
    batch.insert(batch.end(), ended.begin(), ended.end());
    if (batch.size() > 10) {
        active_touch_pointers_ = previouslyActive;
        TXDR_LOG_WARN("Rejecting synthetic touch frame above Windows 10-contact limit.");
        return;
    }
    std::sort(batch.begin(), batch.end(), [](const auto& a, const auto& b) {
        return a.touchInfo.pointerInfo.pointerId < b.touchInfo.pointerInfo.pointerId;
    });
    if (!batch.empty()) {
        if (!InjectSyntheticPointerInput(touch_device_, batch.data(), static_cast<UINT32>(batch.size()))) {
            const DWORD error = GetLastError();
            const ULONGLONG now = GetTickCount64();
            if (now - last_touch_error_log_ms_ >= 5000) {
                last_touch_error_log_ms_ = now;
                std::ostringstream detail;
                const POINT virtualOrigin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
                detail << "InjectSyntheticPointerInput(PT_TOUCH) failed err=" << error
                       << " count=" << batch.size()
                       << " monitor=" << target_rect_.left << "," << target_rect_.top << ","
                       << target_rect_.right << "," << target_rect_.bottom
                       << " virtual_origin=" << virtualOrigin.x << "," << virtualOrigin.y << " batch=";
                for (size_t i = 0; i < batch.size(); ++i) {
                    const auto& touch = batch[i].touchInfo;
                    const auto flags = touch.pointerInfo.pointerFlags;
                    const char* state = (flags & POINTER_FLAG_DOWN) ? "DOWN"
                        : (flags & POINTER_FLAG_CANCELED) ? "CANCEL"
                        : (flags & POINTER_FLAG_UP) ? "UP"
                        : "UPDATE";
                    if (i) detail << ";";
                    detail << "id=" << touch.pointerInfo.pointerId << " state=" << state << " type="
                           << touch.pointerInfo.pointerType << " flags=0x" << std::hex << flags << std::dec
                           << " xy=" << touch.pointerInfo.ptPixelLocation.x << ","
                           << touch.pointerInfo.ptPixelLocation.y << " contact="
                           << touch.rcContact.left << "," << touch.rcContact.top << ","
                           << touch.rcContact.right << "," << touch.rcContact.bottom
                           << " mask=0x" << std::hex << touch.touchMask << std::dec
                           << " pressure=" << touch.pressure
                           << " time=" << touch.pointerInfo.dwTime
                           << " perf=" << touch.pointerInfo.PerformanceCount;
                }
                TXDR_LOG_WARN(detail.str());
            }
            RecoverTouchDevice();
            for (const auto& [id, previous] : previouslyActive) {
                if (!endedIds.contains(id)) touch_recovery_pointers_[id] = previous;
            }
            for (const auto& [id, attemptedDown] : downAttempts) {
                if (!endedIds.contains(id)) touch_recovery_pointers_[id] = attemptedDown;
            }
        } else {
            last_touch_injection_ms_ = GetTickCount64();
            for (uint32_t id : updatedIds) touch_recovery_pointers_.erase(id);
        }
    }
}

void InputInjector::KeepTouchAlive() {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (!touch_device_ || active_touch_pointers_.empty()) return;
    const ULONGLONG now = GetTickCount64();
    if (last_touch_injection_ms_ && now - last_touch_injection_ms_ < 50) return;

    std::vector<POINTER_TYPE_INFO> batch;
    batch.reserve(active_touch_pointers_.size());
    for (const auto& [pointerId, active] : active_touch_pointers_) {
        auto frame = active;
        frame.touchInfo.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        batch.push_back(frame);
    }
    std::sort(batch.begin(), batch.end(), [](const auto& a, const auto& b) {
        return a.touchInfo.pointerInfo.pointerId < b.touchInfo.pointerInfo.pointerId;
    });
    if (InjectSyntheticPointerInput(touch_device_, batch.data(), static_cast<UINT32>(batch.size()))) {
        last_touch_injection_ms_ = now;
        return;
    }

    const DWORD error = GetLastError();
    if (now - last_touch_error_log_ms_ >= 5000) {
        last_touch_error_log_ms_ = now;
        TXDR_LOG_WARN("InjectSyntheticPointerInput(PT_TOUCH) keepalive failed err=" + std::to_string(error) +
                      " active=" + std::to_string(batch.size()));
    }
    const auto previouslyActive = active_touch_pointers_;
    RecoverTouchDevice();
    touch_recovery_pointers_ = previouslyActive;
}

} // namespace tetherxdr
