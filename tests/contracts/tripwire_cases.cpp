// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/tripwire.hpp>
#include <limits>

namespace circuit::test {
CIRCUIT_TEST("hook sound distinguishes fixed cues from detachment pitch bits") {
    using namespace contracts;
    TraceRecord e{};
    e.kind = TraceKind::tripwire_sound;
    for (const auto a : {1, 3, 4}) {
        e.a = a;
        e.b = 0;
        require(tripwire::valid(e), "fixed hook action");
        e.b = std::bit_cast<std::uint32_t>(1.f);
        require(!tripwire::valid(e), "redundant pitch bits");
    }
    e.a = 2;
    for (float pitch : {1.091195821762085f, 1.3225115537643433f, 1.091933250427246f, 1.2969715595245361f}) {
        e.b = std::bit_cast<std::uint32_t>(pitch);
        require(tripwire::valid(e) && tripwire::pitch(tripwire::Action::detach, e.b) == pitch, "recorded hook pitch");
        e.b |= 1ULL << 32;
        require(!tripwire::valid(e), "reserved pitch bits");
    }
    for (float invalid : {0.f, 1.f, 1.4f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        e.b = std::bit_cast<std::uint32_t>(invalid);
        require(!tripwire::valid(e), "detachment pitch bounds");
    }
    e.b = 0;
    e.a = 257;
    require(!tripwire::valid(e), "no aliasing large actions");
    e.a = 1;
    e.c = 1;
    require(!tripwire::valid(e), "no trailing data");
}
} // namespace circuit::test
