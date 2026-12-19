// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("cauldron contact distinguishes injuries and preserves removed item sound coordinates") {
    using namespace cauldron_event;
    using enum Action;
    static_assert(static_cast<unsigned>(TraceKind::cauldron_contact) == 88);
    static_assert(static_cast<unsigned>(player_lava) == 1 && static_cast<unsigned>(player_extinguished) == 2 &&
                  static_cast<unsigned>(item_destroyed) == 3 && static_cast<unsigned>(neutral_extinguished) == 4 &&
                  static_cast<unsigned>(hostile_extinguished) == 5 && static_cast<unsigned>(creature_ignited) == 6);
    for (auto kind : {player_lava, player_extinguished, item_destroyed, neutral_extinguished,
                      hostile_extinguished, creature_ignited}) {
        for (auto at : {Vec3{-.000001, -59.75, 1.125}, Vec3{-.1249999, -.125, 4.9999999},
                        Vec3{29999982.125, 319.99, -29999982.00001}}) {
            TraceRecord record{{}, TraceKind::cauldron_contact, block_of(at), 12, 0, payload(kind, at)};
            require(record.c && action(record) == kind && describe(record).find("cauldron_contact") != std::string::npos,
                    "kind and trace name");
            const auto value = origin(record);
            const auto eighths = [](double v) { return static_cast<int>(v * 8); };
            require(eighths(at.x) == eighths(value.x) && eighths(at.y) == eighths(value.y) && eighths(at.z) == eighths(value.z),
                    "signed eighths at contact");
            record.kind = TraceKind::container_use;
            require(action(record) == Action{}, "unrelated receipt");
        }
    }
    require(!payload(Action{7}, {}) && !payload(Action{}, {}) &&
            !payload(player_lava, {0, std::numeric_limits<double>::infinity(), 0}),
            "unsupported kind or location");
}
} // namespace
