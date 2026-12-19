// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("splash quenching preserves cauldron coordinates and rejects unassigned bits and subjects") {
    using namespace splash_extinguish;
    static_assert(static_cast<unsigned>(TraceKind::splash_extinguished) == 89);
    static_assert(static_cast<unsigned>(TraceKind::cauldron_contact) == 88);
    const Vec3 at{-.000001, -59.75, 1.125};
    constexpr auto bits = 0x0800100040000000ULL;
    const auto old = cauldron_event::payload(cauldron_event::Action::player_extinguished, at);
    require(old == (bits | 2), "original cauldron bytes");
    for (auto kind : {Subject::player, Subject::neutral, Subject::hostile}) {
        TraceRecord e{{}, TraceKind::splash_extinguished, block_of(at), 12, 0, payload(kind, at)};
        require(e.c == (bits | static_cast<unsigned>(kind)) && subject(e) == kind &&
                describe(e).find("splash_extinguished") != std::string::npos, "subject and fixed point feet");
        require(origin(e) == Vec3{0., -59.75, 1.125} && cauldron_event::action(e) == cauldron_event::Action{},
                "negative coordinates keep their signed eighths and the two events stay distinct");
        for (int bit : {8, 9, 10, 11, 12, 13, 14, 15, 31, 47, 63}) {
            auto invalid = e;
            invalid.c |= 1ULL << bit;
            require(subject(invalid) == Subject{}, "reserved bit rejected");
            invalid.kind = TraceKind::cauldron_contact;
            require(cauldron_event::action(invalid) == cauldron_event::Action{}, "invalid cauldron bits rejected");
        }
        e.b = 1;
        require((subject(e) == kind) == (kind == Subject::player), "only a player has an identity in both words");
        e.kind = TraceKind::cauldron_contact;
        require(subject(e) == Subject{}, "prior event cannot be a splash");
    }
    TraceRecord bad{{}, TraceKind::splash_extinguished, block_of(at), 1, 0, bits | 4};
    require(subject(bad) == Subject{} && !payload(Subject{}, at) && !payload(Subject{4}, at) &&
            !payload(Subject::player, {0, std::numeric_limits<double>::quiet_NaN(), 0}), "unknown subject or position");
}
} // namespace
