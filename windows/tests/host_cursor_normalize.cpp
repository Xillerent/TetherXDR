#include "core/host_cursor.h"

#include <cmath>
#include <iostream>

using namespace tetherxdr;

int main() {
    const RECT target{-1920, 100, 0, 1180};
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    cursor.flags = CURSOR_SHOWING;
    cursor.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cursor.ptScreenPos = POINT{-1920, 100};
    float x = -1.0f, y = -1.0f;
    uint8_t shape = 255;
    bool ok = NormalizeSystemCursor(cursor, target, x, y, shape) &&
              shape == kHostCursorArrow && x == 0.0f && y == 0.0f;

    cursor.ptScreenPos = POINT{-1, 1179};
    ok &= NormalizeSystemCursor(cursor, target, x, y, shape) &&
          std::abs(x - 1.0f) < 0.00001f && std::abs(y - 1.0f) < 0.00001f;

    cursor.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    cursor.ptScreenPos = POINT{-960, 640};
    ok &= NormalizeSystemCursor(cursor, target, x, y, shape) && shape == kHostCursorIBeam &&
          x > 0.49f && x < 0.51f && y > 0.49f && y < 0.51f;

    cursor.flags = 0;
    ok &= !NormalizeSystemCursor(cursor, target, x, y, shape) && shape == kHostCursorHidden;
    cursor.flags = CURSOR_SHOWING | CURSOR_SUPPRESSED;
    ok &= !NormalizeSystemCursor(cursor, target, x, y, shape);
    cursor.flags = CURSOR_SHOWING;
    cursor.hCursor = reinterpret_cast<HCURSOR>(static_cast<uintptr_t>(0x12345));
    cursor.ptScreenPos = POINT{-960, 640};
    ok &= !NormalizeSystemCursor(cursor, target, x, y, shape) && shape == kHostCursorHidden;
    cursor.flags = CURSOR_SHOWING;
    cursor.ptScreenPos = POINT{0, 1180};
    ok &= !NormalizeSystemCursor(cursor, target, x, y, shape);
    const RECT invalid{10, 10, 10, 20};
    cursor.ptScreenPos = POINT{10, 10};
    ok &= !NormalizeSystemCursor(cursor, invalid, x, y, shape);

    if (!ok) {
        std::cerr << "host cursor normalization failed\n";
        return 1;
    }
    std::cout << "PASS: multi-monitor cursor normalization, shape mapping, suppression, visibility, and bounds\n";
    return 0;
}
