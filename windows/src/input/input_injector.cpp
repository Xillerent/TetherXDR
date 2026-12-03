#include "input/input_injector.h"
#include "core/logger.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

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
    if (pen_device_) {
        DestroySyntheticPointerDevice(pen_device_);
        pen_device_ = nullptr;
    }
    if (touch_device_) {
        DestroySyntheticPointerDevice(touch_device_);
        touch_device_ = nullptr;
    }
    active_touch_pointers_.clear();
}

void InputInjector::ResetActivePointers() {
    std::lock_guard<std::mutex> lk(state_mu_);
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
}

void InputInjector::RecreateDevices() {
    std::lock_guard<std::mutex> lk(state_mu_);
    RecoverPenDevice();
    RecoverTouchDevice();
}

// Destroying a synthetic device discards its OS-side pointer lifecycle. Rebuild
// only the failed device so one rejected frame cannot strand all future input.
void InputInjector::RecoverPenDevice() {
    if (pen_device_) DestroySyntheticPointerDevice(pen_device_);
    pen_device_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    pen_in_contact_ = false;
    pen_in_range_ = false;
    last_pen_info_ = {};
}

void InputInjector::RecoverTouchDevice() {
    if (touch_device_) DestroySyntheticPointerDevice(touch_device_);
    touch_device_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    active_touch_pointers_.clear();
}

void InputInjector::SetTargetMonitorRect(const RECT& monitorRect) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (monitorRect.right <= monitorRect.left || monitorRect.bottom <= monitorRect.top ||
        EqualRect(&target_rect_, &monitorRect)) return;
    // An in-flight pointer was created on the old rectangle. End that lifecycle
    // before any Windows events can use coordinates from the new rectangle.
    if (pen_in_range_) RecoverPenDevice();
    if (!active_touch_pointers_.empty()) RecoverTouchDevice();
    target_rect_ = monitorRect;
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

void InputInjector::ExecuteCustomPenAction(PenActionCode action, LONG screenX, LONG screenY) {
    switch (action) {
    case PenActionCode::RightClick: {
        if (screenX >= 0 && screenY >= 0) {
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
    if (!std::isfinite(ev.norm_x) || !std::isfinite(ev.norm_y) || !std::isfinite(ev.pressure) ||
        !std::isfinite(ev.tilt_x_deg) || !std::isfinite(ev.tilt_y_deg) ||
        !std::isfinite(ev.roll_deg) || !std::isfinite(ev.hover_z)) return;
    if (ev.action_code != static_cast<uint32_t>(PenActionCode::None)) {
        LONG cx = -1, cy = -1;
        if (ev.norm_x >= 0.0f && ev.norm_y >= 0.0f) {
            cx = target_rect_.left + static_cast<LONG>(ev.norm_x * (target_rect_.right - target_rect_.left));
            cy = target_rect_.top + static_cast<LONG>(ev.norm_y * (target_rect_.bottom - target_rect_.top));
        }
        ExecuteCustomPenAction(static_cast<PenActionCode>(ev.action_code), cx, cy);
        if (ev.norm_x < 0.0f) return;
    }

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
    const bool newPointer = !pen_in_range_ && (state == PenEventState::Hover || state == PenEventState::Down);
    if ((pen_in_contact_ && (state == PenEventState::Hover || state == PenEventState::Leave ||
                            state == PenEventState::Down)) ||
        (!pen_in_contact_ && (state == PenEventState::Move || state == PenEventState::Up ||
                             state == PenEventState::Cancel)) ||
        (state == PenEventState::Leave && !pen_in_range_)) return;
    POINTER_FLAGS flags = POINTER_FLAG_NONE;
    switch (state) {
    case PenEventState::Hover:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE;
        break;
    case PenEventState::Down:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
        break;
    case PenEventState::Move:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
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

    pen.penFlags = PEN_FLAG_NONE;
    if (ev.buttons & kPenFlagEraser) {
        pen.penFlags |= (PEN_FLAG_ERASER | PEN_FLAG_INVERTED);
    }
    if (ev.buttons & kPenFlagBarrel) {
        pen.penFlags |= PEN_FLAG_BARREL;
    }

    pen.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION;
    pen.pressure = static_cast<UINT32>(std::clamp(ev.pressure, 0.0f, 1.0f) * 1024.0f);
    pen.tiltX = static_cast<INT32>(std::clamp(ev.tilt_x_deg, -90.0f, 90.0f));
    pen.tiltY = static_cast<INT32>(std::clamp(ev.tilt_y_deg, -90.0f, 90.0f));
    int rot = static_cast<int>(std::lround(ev.roll_deg)) % 360;
    if (rot < 0) rot += 360;
    pen.rotation = static_cast<UINT32>(rot);

    if (!InjectSyntheticPointerInput(pen_device_, &info, 1)) {
        const DWORD error = GetLastError();
        const ULONGLONG now = GetTickCount64();
        if (now - last_pen_error_log_ms_ >= 5000) {
            last_pen_error_log_ms_ = now;
            TXDR_LOG_WARN("InjectSyntheticPointerInput(PT_PEN) failed err=" + std::to_string(error));
        }
        RecoverPenDevice();
        return;
    }

    last_pen_info_ = info;
    switch (state) {
    case PenEventState::Hover: pen_in_range_ = true; pen_in_contact_ = false; break;
    case PenEventState::Down:
    case PenEventState::Move: pen_in_range_ = true; pen_in_contact_ = true; break;
    case PenEventState::Up: pen_in_range_ = true; pen_in_contact_ = false; break;
    case PenEventState::Cancel:
    case PenEventState::Leave: pen_in_range_ = false; pen_in_contact_ = false; break;
    }
}

void InputInjector::InjectTouchBatch(const std::vector<TouchPoint>& points) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (points.empty()) return;
    if (!touch_device_) touch_device_ = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT);
    if (!touch_device_) return;

    const POINT virtualOrigin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
    std::vector<POINTER_TYPE_INFO> ended;
    std::unordered_set<uint32_t> updatedIds;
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
        if (newPointer && pt.state != 1) continue;
        if (newPointer && active_touch_pointers_.size() >= 10) continue;
        switch (pt.state) {
        case 1:
            t.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
            if (newPointer) t.pointerInfo.pointerFlags |= POINTER_FLAG_NEW;
            break;
        case 2: t.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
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
        t.pressure = static_cast<UINT32>(std::clamp(pt.pressure, 0.0f, 1.0f) * 1024.0f);
        updatedIds.insert(pt.pointer_id);
        if (pt.state == 3 || pt.state == 4) {
            ended.push_back(info);
            active_touch_pointers_.erase(pt.pointer_id);
        } else {
            active_touch_pointers_[pt.pointer_id] = info;
        }
    }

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
                TXDR_LOG_WARN("InjectSyntheticPointerInput(PT_TOUCH) failed err=" + std::to_string(error));
            }
            RecoverTouchDevice();
        }
    }
}

} // namespace tetherxdr
