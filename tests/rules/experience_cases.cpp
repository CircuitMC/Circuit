// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "rule_stub.hpp"
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/rules.hpp>
#include <climits>

namespace {
using namespace circuit;
using namespace circuit::gameplay;
using test::require;

CIRCUIT_TEST("experience queries preserve the signed requirements measured at extreme levels") {
    // Set 3 points at level zero, then change the level without changing
    // progress. Both server versions reported these exact whole points.
    PlayerInventory p{};
    experience::set_points(p, 3);
    for (const auto& [level, points] : {std::pair{238609311, 920350144}, {238609312, -920350144},
                                       {477218606, 0}, {477218607, 3}, {INT_MAX, 920350080}, {0, 3}}) {
        p.xp_level = level;
        require(experience::points_at_level(p) == points, "signed requirement times the retained progress");
    }
    p.xp_progress = std::numeric_limits<float>::quiet_NaN();
    require(!experience::points_at_level(p) && !experience::after_points(&p, 1), "no conversion of non-finite input");
    p.xp_level = experience::last_point_level;
    p.xp_progress = 1;
    require(experience::points_at_level(p) == INT_MAX, "the rounded product fits the reply");
    require(!experience::after_points(&p, 1), "reject a carry across the signed boundary");
    p.xp_progress = 0;
    require(experience::after_points(&p, 1).has_value(), "the last representable level is still usable");
    require(!experience::after_points(&p, INT_MAX), "reject a large carry from zero");
    p.xp_level = 0;
    p.xp_total = 30;
    experience::give_points(p, INT_MAX);
    require(p.xp_total == 0 && p.xp_level > 0 && p.xp_progress < 1, "ordinary total wraps separately");
    experience::give_points(p, INT_MIN);
    require(p.xp_level == 0 && p.xp_total == 0 && p.xp_progress == 0, "a large withdrawal terminates at zero");
}

struct Scene final : test::rules::RuleStub {
    using RuleStub::RuleStub;
    PlayerInventory inv{};
    Entity orb{EntityKind::experience_orb};
    std::vector<TraceKind> events;

    const PlayerInventory* peek_player(contracts::PlayerKey) override { return &inv; }
    PlayerInventory& player(contracts::PlayerKey) override { return inv; }
    const Entity* peek_entity(EntityId) override { return &orb; }
    std::optional<Presence> presence_of(contracts::PlayerKey) override { return Presence{}; }
    std::uint32_t record(TraceKind kind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override {
        events.push_back(kind);
        return static_cast<std::uint32_t>(events.size());
    }
};

CIRCUIT_TEST("unrepresentable experience grants reject before orb pickup or command mutation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Scene scene(**contracts::BundleRegistry::select_for_simulation(game));
        scene.inv.avatar.emplace();
        scene.inv.player = {3, 5};
        scene.orb.orb().experience = 7;
        scene.orb.orb().orbs = 2;
        const auto key = scene.inv.player;
        for (auto level : {238609312, 477218606, 477218607, INT_MAX}) {
            scene.events.clear();
            apply_command(scene, {1, contracts::ChangeExperience{key, level, true, true}});
            require(scene.inv.xp_level == level, "level assignment is independent of points");
            scene.events.clear();
            const auto before = scene.inv;
            apply_command(scene, {2, contracts::ChangeExperience{key, 1, false, true}});
            apply_command(scene, {3, contracts::ChangeExperience{key, -1, false, false}});
            apply_command(scene, {4, contracts::PickUp{key, scene.orb.id, 36, false}});
            require(scene.events == std::vector<TraceKind>(3, TraceKind::command_rejected) &&
                        scene.inv == before && scene.orb.orb().orbs == 2, "no repair, cooldown or pickup");
            experience::set_points(scene.inv, 1);
            experience::give_points(scene.inv, INT_MIN);
            require(scene.inv == before, "direct callers cannot divide by zero or a wrapped requirement");
        }
        apply_command(scene, {5, contracts::ChangeExperience{key, 0, true, true}});
        apply_command(scene, {6, contracts::ChangeExperience{key, 7, false, false}});
        require(scene.inv.xp_level == 1 && scene.inv.xp_total == 7, "normal operation resumes at representable levels");
    }
}
} // namespace
