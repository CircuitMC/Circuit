// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>

namespace {
using namespace circuit::test;

constexpr PlayerKey feeder{43, 162};
constexpr EntityId cow_id{4321};
constexpr Vec3 stand{-2.5, 1, -3.25};

struct Feeding final : rules::RuleStub {
    using RuleStub::RuleStub;
    Feeding(const VersionBundle& bundle, const PlayerAvatar& actor)
        : RuleStub(bundle), inv{.player = feeder, .cursor = {}, .anvil_name = {},
                                .known_crafting = {}, .drag_slots = {}, .avatar = actor, .pearls = {}, .saved_boat = {}, .shoulders = {}} {}
    Entity cow{EntityKind::cow};
    PlayerInventory inv;
    std::vector<TraceRecord> events;
    AvatarPoses poses;

    std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{1}; }
    const Entity* peek_entity(EntityId id) override { return id == cow.id ? &cow : nullptr; }
    Entity* entity(EntityId id) override { return id == cow.id ? &cow : nullptr; }
    std::optional<Presence> presence_of(PlayerKey) override { return Presence{feeder, stand}; }
    const PlayerInventory* peek_player(PlayerKey) override { return &inv; }
    PlayerInventory& player(PlayerKey) override { return inv; }
    std::uint32_t record(TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        events.push_back({{}, kind, pos, a, b, c, dimension()});
        return static_cast<std::uint32_t>(events.size() - 1);
    }
};

CIRCUIT_TEST("adult feeding reports the target before charging and stays silent on refusal or growth") {
    constexpr PlayerUseAnimal use{feeder, cow_id, 0, true};
    constexpr PlayerFeedAnimal feed{feeder, cow_id};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Feeding ctx(**BundleRegistry::select_for_replay(id, player_rules),
                    PlayerAvatar{.living = {}, .position = stand, .game_mode = 0});
        ctx.inv.slots[36] = {items::wheat, 3};
        ctx.cow.id = cow_id;
        ctx.cow.position = {-1.5, 1.25, -2.125};
        ctx.cow.animal() = {{0, -8, {}, true}, true};
        apply_command(ctx, {8, use}, &ctx.poses);
        const TraceRecord start{{}, TraceKind::animal_love_started, {-2, 1, -3}, cow_id.value};
        require(ctx.events.size() == 3 && ctx.events[0].kind == TraceKind::command_applied && ctx.events[1] == start &&
                ctx.events[2].kind == TraceKind::player_slot_changed && ctx.inv.slots[36].count == 2 &&
                ctx.cow.animal().timers.in_love == 600 && ctx.cow.animal().love_cause == feeder,
                "one event for an eligible adult, with the original feet block and durable ID");

        ctx.events.clear();
        apply_command(ctx, {9, feed}, &ctx.poses);
        require(ctx.events.size() == 1 && ctx.events.front().kind == TraceKind::command_rejected, "already in love");
        ctx.events.clear();
        ctx.cow.animal() = {{-400, 0, {}, true}, true};
        apply_command(ctx, {10, feed}, &ctx.poses);
        require(ctx.events.size() == 2 && ctx.events[0].kind == TraceKind::command_applied &&
                ctx.events[1].kind == TraceKind::player_slot_changed && ctx.cow.animal().timers.age == -360,
                "successful juvenile growth has no adult feedback");

        for (auto rules_id : {identity_rules, player_rules}) {
            Feeding empty(**BundleRegistry::select_for_replay(id, rules_id));
            apply_command(empty, {11, use}, nullptr);
            require(empty.events.size() == 1 && empty.events.front().kind == TraceKind::command_rejected,
                    "inactive input or missing pose cannot produce feedback");
        }
    }
}
} // namespace
