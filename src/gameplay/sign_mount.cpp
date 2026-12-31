// SPDX-License-Identifier: AGPL-3.0-only
#include "sign_use.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <cmath>

namespace circuit::gameplay::detail::signs {
namespace {
using contracts::Direction;
using enum Direction;
bool axis_x(Direction d) { return d == east || d == west; }
std::string_view name(BlockState block) {
    return registry::game_name(*registry::block_of(block.registry_state()));
}

std::string property(BlockState state, std::string_view key) {
    for (const auto& [k, v] : registry::properties(state.registry_state()))
        if (key == k) return std::string(v);
    return {};
}

bool wall(BlockState s) { return name(s).ends_with("_wall_hanging_sign"); }

// Non-cardinal ceiling rotations have no axis to align a pair of chains.
bool aligned(BlockState above, Direction view) {
    if (wall(above)) {
        const auto facing = property(above, "facing");
        return (facing == "east" || facing == "west") == axis_x(view);
    }
    const auto rotation = property(above, "rotation");
    return axis_x(view) ? rotation == "4" || rotation == "12" : rotation == "0" || rotation == "8";
}

bool overhead(RuleContext& ctx, BlockState s) {
    if (hanging_sign(s)) return true;
    const auto id = physics::registry_state_of(s);
    return id && registry::supports_middle(*id, down, ctx.bundle().schema.content_release);
}

std::optional<BlockState> state(std::uint32_t id, const std::vector<registry::Property>& props) {
    const auto raw = registry::state_of(id, props);
    if (!raw) return std::nullopt;
    return BlockState::registered(*raw);
}
} // namespace

bool extend(BlockState clicked, Direction face, const ItemStack& held) {
    if (!hanging_sign(clicked) || held.empty()) return false;
    const auto* item = items::info(held.item);
    if (!item || !item->name.ends_with("_hanging_sign")) return false;
    return wall(clicked) ? !is_horizontal(face) || !aligned(clicked, face) : face == down;
}

std::optional<BlockState> mount(RuleContext& ctx, BlockPos pos, BlockState initial, const contracts::PlayerUse& use) {
    const auto release = ctx.bundle().schema.content_release;
    const auto wet = ctx.block(pos) == blocks::water_source() ? "true" : "false";
    if (use.face == down) {
        const auto above = ctx.block(pos.relative(up));
        if (!overhead(ctx, above)) return std::nullopt;
        const auto id = physics::registry_state_of(above);
        const bool full = id && registry::sturdy_face(*id, down, release);
        const bool attached = use.sneaking || (!full && !(hanging_sign(above) && aligned(above, use.horizontal)));
        const auto facing = opposite(use.horizontal);
        const auto turns = attached ? static_cast<int>(std::floor(std::remainder(use.yaw, 360.f) / 22.5f + 8.5f)) & 15 :
                           facing == south ? 0 : facing == west ? 4 : facing == north ? 8 : 12;
        return state(*registry::block_of(initial.registry_state()), {{"attached", attached ? "true" : "false"},
                     {"rotation", std::to_string(turns)}, {"waterlogged", wet}});
    }
    if (!is_horizontal(use.face)) return std::nullopt;
    const auto side = opposite(use.face);
    const auto anchor = ctx.block(pos.relative(side));
    const auto id = physics::registry_state_of(anchor);
    if (hanging_sign(anchor)) {
        if (!wall(anchor) || aligned(anchor, side)) return std::nullopt;
    } else if (!id || !registry::sturdy_face(*id, use.face, release)) return std::nullopt;
    auto type = std::string(name(initial));
    type.insert(type.size() - std::string_view{"hanging_sign"}.size(), "wall_");
    const auto block = registry::find_block(release, type);
    if (!block) return std::nullopt;
    // Select the horizontal normal perpendicular to the support, facing the player.
    const auto yaw = std::remainder(use.yaw, 360.f);
    // Looking straight along the support's normal, it turns to the left (placement/official_items).
    const auto facing = axis_x(side) ? (yaw >= -90.f && yaw < 90.f ? "north" : "south")
                                     : (yaw >= 0.f && yaw < 180.f ? "east" : "west");
    return state(*block, {{"facing", facing}, {"waterlogged", wet}});
}

void support_change(RuleContext& ctx, BlockPos pos, BlockState s, Direction from) {
    if (hanging_sign(s)) {
        // A wall hanging sign remains after its lateral support is removed.
        if (wall(s) || from != up || overhead(ctx, ctx.block(pos.relative(up)))) return;
    } else {
        const auto facing = property(s, "facing");
        const auto side = facing == "north" ? south : facing == "south" ? north :
                          facing == "west" ? east : facing == "east" ? west : down;
        if (from != side || supported_at(ctx, pos, s)) return;
    }
    ctx.record(contracts::TraceKind::level_event, pos, 2001, s.raw());
    destroy_block(ctx, pos, false);
}
} // namespace circuit::gameplay::detail::signs
