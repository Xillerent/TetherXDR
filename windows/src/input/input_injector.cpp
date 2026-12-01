#include "input/input_injector.h"
#include "core/logger.h"

#include <algorithm>
#include <cmath>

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
    if (pen_device_) {
        DestroySyntheticPointerDevice(pen_device_);
        pen_device_ = nullptr;
    }
    if (touch_device_) {
        DestroySyntheticPointerDevice(touch_device_);
        touch_device_ = nullptr;
    }
}

void InputInjector::SetTargetMonitorRect(const RECT& monitorRect) {
    if (monitorRect.right > monitorRect.left && monitorRect.bottom > monitorRect.top) {
        target_rect_ = monitorRect;
    }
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
    if (ev.action_code != static_cast<uint32_t>(PenActionCode::None)) {
        LONG cx = -1, cy = -1;
        if (ev.norm_x >= 0.0f && ev.norm_y >= 0.0f) {
            cx = target_rect_.left + static_cast<LONG>(ev.norm_x * (target_rect_.right - target_rect_.left));
            cy = target_rect_.top + static_cast<LONG>(ev.norm_y * (target_rect_.bottom - target_rect_.top));
        }
        ExecuteCustomPenAction(static_cast<PenActionCode>(ev.action_code), cx, cy);
        if (ev.norm_x < 0.0f) return;
    }

    if (!pen_device_) return;

    float nx = std::clamp(ev.norm_x, 0.0f, 1.0f);
    float ny = std::clamp(ev.norm_y, 0.0f, 1.0f);
    LONG px = target_rect_.left + static_cast<LONG>(std::lround(nx * static_cast<float>(target_rect_.right - target_rect_.left - 1)));
    LONG py = target_rect_.top  + static_cast<LONG>(std::lround(ny * static_cast<float>(target_rect_.bottom - target_rect_.top - 1)));

    POINTER_TYPE_INFO info{};
    info.type = PT_PEN;
    auto& pen = info.penInfo;
    pen.pointerInfo.pointerType = PT_PEN;
    pen.pointerInfo.pointerId = 1;
    pen.pointerInfo.ptPixelLocation.x = px;
    pen.pointerInfo.ptPixelLocation.y = py;

    auto state = static_cast<PenEventState>(ev.state);
    POINTER_FLAGS flags = POINTER_FLAG_NONE;
    switch (state) {
    case PenEventState::Hover:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE;
        pen_in_range_ = true;
        pen_in_contact_ = false;
        break;
    case PenEventState::Down:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
        pen_in_range_ = true;
        pen_in_contact_ = true;
        break;
    case PenEventState::Move:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
        pen_in_range_ = true;
        pen_in_contact_ = true;
        break;
    case PenEventState::Up:
        flags = POINTER_FLAG_INRANGE | POINTER_FLAG_UP;
        pen_in_contact_ = false;
        break;
    case PenEventState::Cancel:
        flags = POINTER_FLAG_CANCELED | POINTER_FLAG_UP;
        pen_in_contact_ = false;
        pen_in_range_ = false;
        break;
    case PenEventState::Leave:
        flags = POINTER_FLAG_UPDATE; // Clears INRANGE cleanly
        pen_in_contact_ = false;
        pen_in_range_ = false;
        break;
    }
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

    InjectSyntheticPointerInput(pen_device_, &info, 1);
}

void InputInjector::InjectTouchBatch(const std::vector<TouchPoint>& points) {
    if (!touch_device_ || points.empty()) return;

    std::vector<POINTER_TYPE_INFO> batch;
    batch.reserve(std::min<size_t>(points.size(), 10));

    for (size_t i = 0; i < points.size() && i < 10; ++i) {
        const auto& pt = points[i];
        float nx = std::clamp(pt.norm_x, 0.0f, 1.0f);
        float ny = std::clamp(pt.norm_y, 0.0f, 1.0f);
        LONG px = target_rect_.left + static_cast<LONG>(std::lround(nx * static_cast<float>(target_rect_.right - target_rect_.left - 1)));
        LONG py = target_rect_.top  + static_cast<LONG>(std::lround(ny * static_cast<float>(target_rect_.bottom - target_rect_.top - 1)));

        POINTER_TYPE_INFO info{};
        info.type = PT_TOUCH;
        auto& t = info.touchInfo;
        t.pointerInfo.pointerType = PT_TOUCH;
        t.pointerInfo.pointerId = pt.pointer_id;
        t.pointerInfo.ptPixelLocation.x = px;
        t.pointerInfo.ptPixelLocation.y = py;

        switch (pt.state) {
        case 1: t.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
        case 2: t.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
        case 3: t.pointerInfo.pointerFlags = POINTER_FLAG_UP; break;
        default: t.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED; break;
        }

        t.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
        LONG r = std::max<LONG>(2, static_cast<LONG>(pt.radius_x));
        t.rcContact = { px - r, py - r, px + r, py + r };
        t.pressure = static_cast<UINT32>(std::clamp(pt.pressure, 0.0f, 1.0f) * 1024.0f);
        batch.push_back(info);
    }

    if (!batch.empty()) {
        InjectSyntheticPointerInput(touch_device_, batch.data(), static_cast<UINT32>(batch.size()));
    }
}

} // namespace tetherxdr
