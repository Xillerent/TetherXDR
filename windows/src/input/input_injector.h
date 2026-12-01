#pragma once

#include <windows.h>
#include <cstdint>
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

    bool IsSyntheticPointerReady() const { return pen_device_ != nullptr; }

private:
    void ExecuteCustomPenAction(PenActionCode action, LONG screenX, LONG screenY);
    void SendKeyChord(WORD vkModifier, WORD vkKey);

    HSYNTHETICPOINTERDEVICE pen_device_ = nullptr;
    HSYNTHETICPOINTERDEVICE touch_device_ = nullptr;
    RECT target_rect_{0, 0, 2420, 1668};
    bool pen_in_contact_ = false;
    bool pen_in_range_ = false;
};

} // namespace tetherxdr
