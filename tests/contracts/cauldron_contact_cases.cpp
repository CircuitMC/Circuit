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
    static_assert(static_cast<unsigned>(neutral_immersed) == 7 && static_cast<unsigned>(hostile_immersed) == 8);
    for (auto kind : {player_lava, player_extinguished, item_destroyed, neutral_extinguished,
                      hostile_extinguished, creature_ignited, neutral_immersed, hostile_immersed}) {
        for (auto at : {Vec3{-.000001, -59.75, 1.125}, Vec3{-.1249999, -.125, 4.9999999},
                        Vec3{29999982.125, 319.99, -29999982.00001}}) {
            TraceRecord record{{}, TraceKind::cauldron_contact, block_of(at), 12, 0, payload(kind, at)};
            require(record.c && action(record) == kind && describe(record).find("cauldron_contact") != std::string::npos,
                    "kind and trace name");
            const auto value = origin(record);
            const auto eighths = [](double v) { return static_cast<int>(v * 8); };
            require(eighths(at.x) == eighths(value.x) && eighths(at.y) == eighths(value.y) && eighths(at.z) == eighths(value.z),
                    "signed eighths at contact");
            if (kind == neutral_immersed || kind == hostile_immersed) {
                auto bad = record;
                bad.b = 1;
                require(action(bad) == Action{}, "a creature cannot have a player key");
                bad.b = bad.a = 0;
                require(action(bad) == Action{}, "a creature must have an entity identity");
            }
            record.kind = TraceKind::container_use;
            require(action(record) == Action{}, "unrelated receipt");
        }
    }
    require(!payload(Action{10}, {}) && !payload(Action{}, {}) &&
            !payload(player_lava, {0, std::numeric_limits<double>::infinity(), 0}),
            "unsupported kind or location");
}

CIRCUIT_TEST("lightning contact keeps both creature and bolt identities for the delayed fire flag") {
    using namespace cauldron_event;
    static_assert(static_cast<unsigned>(Action::creature_struck) == 9);
    const Vec3 at{-.25, -59.75, 1.125};
    TraceRecord record{{}, TraceKind::cauldron_contact, block_of(at), 12, 18, payload(Action::creature_struck, at)};
    record.key.phase = Phase::entities;
    record.key.root = 18;
    require(action(record) == Action::creature_struck && origin(record) == at, "body and source in one contact");
    for (int i = 0; i != 7; ++i) {
        auto bad = record;
        switch (i) {
        case 0: bad.a = 0; break;
        case 1: bad.b = 0; break;
        case 2: bad.a = bad.b; break;
        case 3: bad.key.root = bad.a; break;
        case 4: bad.key.phase = Phase::commands; break;
        case 5: bad.c |= 256; break;
        case 6: bad.kind = TraceKind::animal_environment_hurt; break;
        }
        require(!static_cast<unsigned>(action(bad)), "unrelated events cannot suppress visible burning");
    }
}

} // namespace
