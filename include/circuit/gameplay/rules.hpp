// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/rng.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

// Entry points of circuit-reference-rules-v0. Each function is one root: an
// executor calls it in the phase's serial order with a context whose updater
// is idle. Immediate reactions complete before the function returns.
namespace circuit::gameplay {

class AvatarPoses;

// Reject inactive inputs before allocating identities or advancing the clock.
[[nodiscard]] inline bool executable_inputs(const std::vector<contracts::Command>& inputs,
                                            std::string_view rules, std::string_view bundle_id = {}) noexcept {
    return contracts::supports_extensions(inputs, rules, bundle_id);
}

// Applies one non-ticket command and records command_applied or
// command_rejected. Ticket commands are executor-owned (see TicketSet).
// Animal use requires the sampled pose from this tick.
// An in-world command reuses actor validation and placement. Only
// externally admitted records emit command_applied/command_rejected.
[[nodiscard]] contracts::Result<std::function<void()>> plan_summon(RuleContext&, const contracts::CommandBody&);
bool apply_summon(RuleContext&, const contracts::CommandBody&);
bool apply_spawnpoint(RuleContext&, const contracts::SetPlayerSpawn&, contracts::DimensionId);
bool apply_inventory(RuleContext&, const contracts::CommandBody&);
void apply_command(RuleContext& ctx, const contracts::Command& command, const AvatarPoses* poses = nullptr);

void run_scheduled_tick(RuleContext& ctx, TickList list, const ScheduledTick& tick);
// Whether a block tick taken for this game tick still counts as scheduled until
// it runs. An observer that sees a change while its tick waits asks for another
// one (wire_watchers); the older rule sets keep the order of their recordings.
[[nodiscard]] constexpr bool drained_tick_counts(std::string_view rules, BlockType block) noexcept {
    return block != BlockType::other && !(block == BlockType::observer && rules == contracts::portal_rules);
}
// A storm still ticks its columns with randomTickSpeed set to zero.
[[nodiscard]] inline bool thunderstorm(RuleContext& ctx) {
    return ctx.dimension() == contracts::DimensionId::overworld &&
           ctx.bundle().rules->id == contracts::portal_rules && ctx.sky().thundering;
}
// One chunk's random ticks (random_ticks.cpp): lightning, randomTickSpeed precipitation
// checks from the level random, then randomTickSpeed positions picked in
// each of its `sections` sections, from the bottom, that holds blocks taking
// random ticks when its turn comes.
void run_random_ticks(RuleContext& ctx, ChunkPos chunk, std::int32_t sections);
// The order the official servers tick their random-ticking chunks in. With
// `ringed`, the chunks around them, which take only block ticks, share their
// table (circuit-reference-rules-v15).
std::vector<ChunkPos> random_tick_order(std::vector<ChunkPos> chunks, bool ringed = false);
// A level's order between ticks. reset() asks for the chunks to be chosen
// again; the order itself is built only when others were chosen.
class RandomTickOrder {
public:
    void reset() { stale_ = true; }
    [[nodiscard]] bool stale() const { return stale_; }
    const std::vector<ChunkPos>& of(std::vector<ChunkPos> chunks, bool ringed);
    [[nodiscard]] const std::vector<ChunkPos>& chunks() const { return order_; }
    [[nodiscard]] std::uint64_t builds() const { return builds_; }

private:
    std::vector<ChunkPos> chosen_, order_;
    std::uint64_t builds_{};
    bool ringed_{}, stale_{true};
};
void run_block_event(RuleContext& ctx, const BlockEvent& event);
void run_entity(RuleContext& ctx, EntityId id);
// A new experience orb's first motion, drawn from its own random (seeded
// with its id): what experience given outside the command phase waits for
// until the commit gives the orb its id (OrbPayload::launch).
void launch_orb(Entity& orb, contracts::OrbMotion motion);
void run_block_entity(RuleContext& ctx, BlockPos pos);
// The maps players hold (map_explore.cpp), after every level ran, as on both
// official servers, serially like the command phase: first the holders of
// every map who no longer carry it are forgotten; then, per level (the
// context's), each player there explores the filled map in their main hand,
// then the one in their off hand.
void forget_map_holders(RuleContext& ctx);
void explore_held_maps(RuleContext& ctx);
// One map explored by a player at `position` (the map's holder's step counted
// first); whether a pixel changed.
bool explore_map(RuleContext& ctx, MapData& map, contracts::PlayerKey player, contracts::Vec3 position);

// Rule primitives, exposed for fixtures.
bool set_block(RuleContext& ctx, BlockPos pos, BlockState state);
// Whether a block can be replaced, by a falling block that lands in it (and
// so falls into it): air, water, grass, snow and others (falling.cpp).
bool block_replaceable(BlockState s);
// How buckets and fluids treat a block (buckets.cpp; for checks against the
// official servers): whether it takes poured water, whether water and lava
// replace it, and the fluid it holds ("water", "flowing_water", "lava" or
// "flowing_lava", with its amount from 1 to 8), if any.
bool takes_poured_water(BlockState s);
// Whether flowing water (or lava) goes into a block, washing it away
// (nature.cpp; for checks against the official servers).
bool fluid_flows_into(BlockState s, bool lava);
bool fluids_replace(BlockState s);
std::optional<std::pair<std::string_view, int>> fluid_state(BlockState s);
// A block's blast resistance (its water's, 100, when waterlogged).
// Before v15 water protects only the blocks without rules of their own.
float blast_resistance(BlockState s, bool modeled_water = true);
// Whether power reaches the blocks beside a block through it.
bool redstone_conductor(BlockState s) noexcept;
// Fences, panes and walls (for checks against the official servers): whether
// the connector `connector` joins `neighbor` beside it on `side`, and the
// state a wall with sides joined as given (north, east, south, west) takes
// under `above` in `release`.
bool connector_joins(BlockState connector, BlockState neighbor, contracts::Direction side);
BlockState wall_under(BlockState wall, std::array<bool, 4> joined, BlockState above, std::string_view release);
// The shape stairs take with `around` on their north, east, south and west
// (for checks against the official servers).
BlockState stairs_with_neighbors(BlockState stairs, std::array<BlockState, 4> around);
// Whether a block that needs support (torches, lanterns, ladders, carpets,
// flowers, saplings) can stay with `around(d)` on each side (for checks
// against the official servers); blocks that need none always can.
bool block_supported(BlockState s, const std::function<BlockState(contracts::Direction)>& around, std::string_view release);
// Whether a block without rules of its own runs scheduled block ticks:
// falling blocks fall in them, sugar cane, cacti, vines and dripleaf stems
// break, big dripleaves tilt, farmland turns to dirt and fire burns.
bool block_ticks_scheduled(BlockState s);
// The same with `near(offset)` the block at any offset from it (sugar cane
// reads the blocks beside its ground, fire its flammable neighbors) and the
// light at its cell (mushrooms).
bool block_supported_near(BlockState s, const std::function<BlockState(contracts::BlockPos offset)>& near, std::string_view release,
                          std::uint8_t light = 15);
// Whether a door a player places takes its hinge on the right (for checks
// against the official servers): `sides` are the blocks to its left, above
// them, to its right and above them (as one faces the door's way), `along`
// how far the click hit right of the middle. A door of its kind on one side
// only puts the hinge on the other; else the side with more full blocks
// gets it; else the click's side, left for the middle.
bool door_right_hinge(BlockState door, std::array<BlockState, 4> sides, double along);
std::uint8_t received_power(RuleContext& ctx, BlockPos pos);

// Positions outside the level's height or the border are never loaded.
constexpr bool in_world(const contracts::WorldShape& shape, BlockPos pos) noexcept {
    return shape.contains_y(pos.y) && contracts::within_border(pos);
}
template<class Context>
[[nodiscard]] bool entity_level(const Context& ctx, double y) { return entity_level(ctx.bundle(), ctx.world(), y); }
// In the overworld.
constexpr bool in_world(const contracts::VersionBundle& bundle, BlockPos pos) noexcept { return in_world(bundle.world, pos); }

} // namespace circuit::gameplay
