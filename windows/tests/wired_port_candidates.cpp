#include "transport/wired_port_candidates.h"

#include <cassert>
#include <vector>

int main() {
    using namespace tetherxdr;
    assert((WiredPortCandidates(true, 27420) == std::vector<uint16_t>{27420, 27015}));
    assert((WiredPortCandidates(true, 27015) == std::vector<uint16_t>{27015, 27420}));
    assert((WiredPortCandidates(true, 31000) == std::vector<uint16_t>{31000, 27420, 27015}));
    assert((WiredPortCandidates(false, 31000) == std::vector<uint16_t>{31000}));
    assert((WiredPortCandidates(false, 0) == std::vector<uint16_t>{0}));
    assert(!IsValidWiredPort(0));
    assert(!IsValidWiredPort(-1));
    assert(IsValidWiredPort(1));
    assert(IsValidWiredPort(65535));
    assert(!IsValidWiredPortSettings(true, 27423));
    assert(IsValidWiredPortSettings(false, 27423));
}
