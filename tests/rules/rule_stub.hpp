// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <stdexcept>

namespace circuit::test::rules {
using namespace circuit::gameplay;

// Supply only the parts of RuleContext that the rule under test needs.
class RuleStub : public RuleContext {
public:
    using RuleContext::RuleContext;
    BlockState load_block(BlockPos) override { unused(); }
    void write_block(BlockPos, BlockState) override { unused(); }
    [[noreturn]] static void unused() { throw std::logic_error("unexpected rule operation"); }
    Tick now() const override { return 0; }
    std::int32_t game_rule(std::string_view) override { unused(); }
    std::uint8_t light(BlockPos) override { unused(); }
    std::uint8_t sky_light(BlockPos) override { unused(); }
    std::uint8_t block_light(BlockPos) override { unused(); }
    bool player_near(ChunkPos) override { unused(); }
    std::optional<Presence> nearest_player(contracts::Vec3, double) override { unused(); }
    std::optional<Presence> presence_of(contracts::PlayerKey) override { unused(); }
    bool final_ids() const noexcept override { return true; }
    bool section_ticks_randomly(ChunkPos, std::int32_t) override { unused(); }
    std::uint8_t difficulty() override { unused(); }
    Sky sky() override { unused(); }
    std::optional<contracts::Generation> chunk_generation(ChunkPos) override { unused(); }
    bool has_tick(TickList, BlockPos, BlockType) override { unused(); }
    void add_tick(TickList, BlockPos, BlockType, Tick, std::int8_t, std::uint32_t) override { unused(); }
    bool has_block_event(const BlockEvent&) override { unused(); }
    std::size_t torch_turn_offs(BlockPos, Tick, bool) override { unused(); }
    void add_block_event(const BlockEvent&, std::uint32_t) override { unused(); }
    const BlockEntity* peek_block_entity(BlockPos) override { unused(); }
    BlockEntity* block_entity(BlockPos) override { unused(); }
    void create_block_entity(BlockPos, BlockType) override { unused(); }
    void remove_block_entity(BlockPos) override { unused(); }
    std::vector<EntityId> entities_in_cell(BlockPos) override { unused(); }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override { unused(); }
    std::vector<EntityId> warden_listeners(BlockPos, BlockPos) override { return {}; }
    void disable_guard(contracts::PlayerKey) override {}
    const Entity* peek_entity(EntityId) override { unused(); }
    EntityId fishing_line(contracts::PlayerKey) override { unused(); }
    EntityId shooter_id(circuit::entity::Uuid) override { unused(); }
    Entity* entity(EntityId) override { unused(); }
    EntityId spawn_entity(const Entity&) override { unused(); }
    void relocate_entity(EntityId, Vec3) override { unused(); }
    void remove_entity(EntityId) override { unused(); }
    const PlayerInventory* peek_player(contracts::PlayerKey) override { unused(); }
    PlayerInventory& player(contracts::PlayerKey) override { unused(); }
    const MapData* peek_map(std::int32_t) override { unused(); }
    MapData* map(std::int32_t) override { unused(); }
    std::vector<std::int32_t> held_maps() override { unused(); }
    std::int32_t add_map(MapData) override { unused(); }
    std::int32_t last_map_id() override { unused(); }
    std::vector<Presence> presences() override { unused(); }
    gameplay::player::Stance player_pose(contracts::PlayerKey) const override { unused(); }
    void remove_dead_player(contracts::PlayerKey) override { unused(); }
    std::optional<std::int32_t> column_top(std::int32_t, std::int32_t) override { unused(); }
    std::vector<BlockPos> lightning_rods(ChunkPos, ChunkPos) const override { unused(); }
    std::uint32_t record(TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override { unused(); }
    RandomSequence& random_sequence(const std::string&, const SequenceIdHash&) override { unused(); }

protected:
    LevelRandom& level_random() override { unused(); }
    std::uint32_t& random_tick_state() override { unused(); }
};
} // namespace circuit::test::rules
