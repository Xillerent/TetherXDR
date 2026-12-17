#include "core/wired_decode_recovery.h"
#include <limits>
int main() {
    tetherxdr::WiredDecodeRecovery r;
    if (r.NeedsKeyframe(0,120,120,117,116)) return 1;
    if (r.NeedsKeyframe(0,0,120,0,0)) return 2;
    if (r.NeedsKeyframe(0,120,0,0,0)) return 3;
    if (r.NeedsKeyframe(0,120,120,112,0)) return 4;
    if (r.NeedsKeyframe(0,120,120,std::numeric_limits<float>::quiet_NaN(),0)) return 5;
    if (!r.NeedsKeyframe(100,120,120,0,0)) return 6;
    if (r.NeedsKeyframe(900100,120,120,0,0)) return 7;
    if (!r.NeedsKeyframe(1000100,120,120,1,0)) return 8;
    if (r.NeedsKeyframe(3000100,120,120,118,118)) return 9;
    return 0;
}
