#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace tetherxdr {
struct SystemCursorImage {
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t hotspot_x = 0;
    uint16_t hotspot_y = 0;
    std::vector<uint8_t> png;
};

// Encodes the pixels and hotspot belonging to the supplied real system cursor.
// Returns false for unsupported background-dependent or invalid cursor shapes.
bool ReadSystemCursorImage(HCURSOR handle, SystemCursorImage& out);
} // namespace tetherxdr
