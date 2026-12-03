#pragma once

#include <windows.h>
#include <cstdint>
#include <mutex>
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
    void InjectTouchBatch(const std::vector<TouchPoint>& points);

    bool IsPenDeviceReady() const { return pen_device_ != nullptr; }
    bool IsTouchDeviceReady() const { return touch_device_ != nullptr; }
    void ResetActivePointers();
    void RecreateDevices();

private:
    void ExecuteCustomPenAction(PenActionCode action, LONG screenX, LONG screenY);
    void SendKeyChord(WORD vkModifier, WORD vkKey);
    POINT SyntheticPointerPosition(float x, float y, POINT virtualOrigin) const;
    void RecoverPenDevice();
    void RecoverTouchDevice();

    HSYNTHETICPOINTERDEVICE pen_device_ = nullptr;
    HSYNTHETICPOINTERDEVICE touch_device_ = nullptr;
    RECT target_rect_{0, 0, 2420, 1668};
    bool pen_in_contact_ = false;
    bool pen_in_range_ = false;
    std::mutex state_mu_;
    POINTER_TYPE_INFO last_pen_info_{};
    std::unordered_map<uint32_t, POINTER_TYPE_INFO> active_touch_pointers_;
    ULONGLONG last_pen_error_log_ms_ = 0;
    ULONGLONG last_touch_error_log_ms_ = 0;
};

} // namespace tetherxdr
