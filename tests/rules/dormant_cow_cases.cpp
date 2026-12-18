// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("a dormant cow activity cannot silently pass through the stationary payload") {
    for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep}) {
        Entity original{kind};
        original.assign_spawn_id({3});
        original.uuid = {15, 7};
        original.animal().timers.no_ai = true;
        original.animal().no_gravity = true;
        if (kind == EntityKind::chicken) original.animal().timers.egg_lay_time = 25;
        require(!entity_payload_fault(original), "unmodified stationary record remains supported");
        const auto check = [&](auto set) {
            auto altered = original;
            set(altered.animal().activity);
            require(entity_payload_fault(altered).has_value() && altered.fields() != original.fields(),
                    "unknown activity is visible to validation and equality");
            auto target = original;
            require(!target.restore_fields(kind, altered.fields()) && target.fields() == original.fields(), "no implicit downgrade on read");
        };
        check([](auto& b) { b.target = {8, 1}; });
        check([](auto& b) { b.elapsed = 1; });
        check([](auto& b) { b.origin = animal::CowOrigin::controlled; });
        check([](auto& b) { b.next = animal::CowDecision::evaluate; });
    }
}
} // namespace
