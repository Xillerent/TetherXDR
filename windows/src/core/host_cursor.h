#pragma once

#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>

#ifndef CURSOR_SUPPRESSED
#define CURSOR_SUPPRESSED 0x00000002
#endif

namespace tetherxdr {

enum HostCursorShape : uint8_t {
    kHostCursorHidden = 0,
    kHostCursorArrow = 1,
    kHostCursorIBeam = 2,
    kHostCursorHand = 3,
    kHostCursorCross = 4,
    kHostCursorResizeHorizontal = 5,
    kHostCursorResizeVertical = 6,
    kHostCursorResizeNwSe = 7,
    kHostCursorResizeNeSw = 8,
    kHostCursorMove = 9,
    kHostCursorNotAllowed = 10,
};

inline uint8_t MapSystemCursorShape(HCURSOR cursor) {
    static const std::array<HCURSOR, 10> handles = [] {
        return std::array<HCURSOR, 10>{
            LoadCursorW(nullptr, IDC_ARROW), LoadCursorW(nullptr, IDC_IBEAM),
            LoadCursorW(nullptr, IDC_HAND), LoadCursorW(nullptr, IDC_CROSS),
            LoadCursorW(nullptr, IDC_SIZEWE), LoadCursorW(nullptr, IDC_SIZENS),
            LoadCursorW(nullptr, IDC_SIZENWSE), LoadCursorW(nullptr, IDC_SIZENESW),
            LoadCursorW(nullptr, IDC_SIZEALL), LoadCursorW(nullptr, IDC_NO)
        };
    }();
    constexpr uint8_t shapes[] = {kHostCursorArrow, kHostCursorIBeam, kHostCursorHand, kHostCursorCross,
                                  kHostCursorResizeHorizontal, kHostCursorResizeVertical,
                                  kHostCursorResizeNwSe, kHostCursorResizeNeSw, kHostCursorMove,
                                  kHostCursorNotAllowed};
    for (size_t i = 0; i < handles.size(); ++i) {
        if (handles[i] && cursor == handles[i]) return shapes[i];
    }
    return kHostCursorHidden;
}

inline bool NormalizeSystemCursor(const CURSORINFO& cursor, const RECT& target,
                                   float& x, float& y, uint8_t& shape) {
    x = y = 0.0f;
    shape = kHostCursorHidden;
    if ((cursor.flags & CURSOR_SUPPRESSED) != 0 || (cursor.flags & CURSOR_SHOWING) == 0 ||
        target.right <= target.left + 1 || target.bottom <= target.top + 1 ||
        cursor.ptScreenPos.x < target.left || cursor.ptScreenPos.x >= target.right ||
        cursor.ptScreenPos.y < target.top || cursor.ptScreenPos.y >= target.bottom) return false;
    shape = MapSystemCursorShape(cursor.hCursor);
    if (shape == kHostCursorHidden) return false;
    x = static_cast<float>(cursor.ptScreenPos.x - target.left) /
        static_cast<float>(target.right - target.left - 1);
    y = static_cast<float>(cursor.ptScreenPos.y - target.top) /
        static_cast<float>(target.bottom - target.top - 1);
    x = std::clamp(x, 0.0f, 1.0f);
    y = std::clamp(y, 0.0f, 1.0f);
    return true;
}

} // namespace tetherxdr
