// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "rule_stub.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test::rules {
using namespace circuit::contracts;

// A cow at the nearest accessible cell to a player with wheat. Count
// every probe, independently of how either engine stores the terrain.
struct Pen : RuleStub {
    explicit Pen(const VersionBundle& bundle) : RuleStub(bundle) {
        cow.assign_spawn_id({1});
        cow.uuid = {1, 2};
        cow.position = {.5, 64., .5};
        cow.velocity.y = -.08 * .98f;
        cow.on_ground = true;
        cow.animal().activity.origin = animal::CowOrigin::mobile;
        user.player = {4, 5};
        user.avatar.emplace().position = {6.5, 64., .5};
        user.slots[hotbar_first] = {items::wheat, 1};
    }
    Tick time{1};
    Entity cow{EntityKind::cow};
    PlayerInventory user;
    std::size_t reads{}, columns{};
    Tick now() const override { return time; }
    std::optional<Generation> chunk_generation(ChunkPos) override { ++columns; return Generation{1}; }
    BlockState load_block(BlockPos p) override {
        ++reads;
        return p.y < 64 || p.x == 1 ? blocks::stone() : blocks::air();
    }
    std::vector<Presence> presences() override { return {{user.player, user.avatar->position}}; }
    const PlayerInventory* peek_player(PlayerKey) override { return &user; }
    const Entity* peek_entity(EntityId) override { return &cow; }
    Entity* entity(EntityId) override { return &cow; }
    void relocate_entity(EntityId, Vec3 feet) override { cow.position = feet; }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override { return {}; }
    std::uint32_t record(TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override { return 0; }
};

} // namespace circuit::test::rules
