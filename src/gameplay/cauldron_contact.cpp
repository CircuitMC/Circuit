// SPDX-License-Identifier: AGPL-3.0-only
#include "cauldron_contact.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace circuit::gameplay::detail {
namespace {

int layers(BlockState state) {
    for (const auto& [name, value] : registry::properties(state.registry_state()))
        if (name == "level" && value.size() == 1 && value[0] >= '1' && value[0] <= '3') return value[0] - '0';
    return 0;
}

BlockState after_extinguishing(std::string_view release, int fill) {
    // A snow cauldron melts. Its remaining layers are water.
    const auto block = *registry::find_block(release, fill == 1 ? "cauldron" : "water_cauldron");
    if (fill == 1) return BlockState::registered(registry::block(block).default_state);
    const std::array props{registry::Property{"level", std::to_string(fill - 1)}};
    return BlockState::registered(registry::state_of(block, props).value());
}

// In 1.21.8 a body that rises above the liquid can still touch it
// during the move. Only cells occupied at the end of the move qualify.
// An open interval on every axis excludes a mere touch at the surface.
bool reaches(const physics::Aabb& body, const physics::Aabb& target, const std::optional<Vec3>& previous) {
    if (body.intersects(target)) return true;
    if (!previous) return false;
    double start{}, end{1.};
    const auto axis = [&](double lo, double hi, double delta, double a, double b) {
        if (!delta) return lo < b && hi > a;
        double first = (a - hi) / delta;
        double last = (b - lo) / delta;
        if (delta < 0) std::swap(first, last);
        start = std::max(start, first);
        end = std::min(end, last);
        return start < end;
    };
    return axis(body.min_y, body.max_y, previous->y - body.min_y, target.min_y, target.max_y) &&
           axis(body.min_x, body.max_x, previous->x - (body.min_x + body.max_x) * .5, target.min_x, target.max_x) &&
           axis(body.min_z, body.max_z, previous->z - (body.min_z + body.max_z) * .5, target.min_z, target.max_z);
}

bool touches(RuleContext& ctx, BlockPos pos, BlockState state, const physics::Aabb& body, int fill,
             const std::optional<Vec3>& previous) {
    const double surface = pos.y + (6 + 3 * fill) / 16.;
    if (ctx.bundle().protocol < 772) return body.min_y < surface && body.max_y > pos.y + .25;
    if (reaches(body, {double(pos.x), pos.y + .25, double(pos.z), pos.x + 1., surface, pos.z + 1.}, previous)) return true;
    // In 1.21.8 the walls also cause contact. A wide animal can
    // intersect the rim while standing above a shallow liquid.
    for (const auto& box : physics::collision_boxes(state, ctx.bundle().schema.content_release))
        if (reaches(body, {pos.x + box.min_x, pos.y + box.min_y, pos.z + box.min_z,
                           pos.x + box.max_x, pos.y + box.max_y, pos.z + box.max_z}, previous)) return true;
    return false;
}

} // namespace

CauldronContact cauldron_contact(RuleContext& ctx, const physics::Aabb& body, bool burning, bool may_modify,
                                   std::optional<Vec3> previous) {
    CauldronContact result;
    if (ctx.bundle().rules->id != contracts::portal_rules) return result;
    const auto cells = body.deflate(1e-5);
    const auto cell = [](double value) { return static_cast<int>(std::floor(value)); };
    // At exactly 0.99999 the upper rim still counts on 1.21.8.
    // Compare in world coordinates before rounding the cell index.
    const int base = cell(body.min_y);
    const int low = base + (body.min_y > base + (1. - 1e-5));
    for (int x = cell(cells.min_x); x <= cell(cells.max_x); ++x)
        for (int y = low; y <= cell(cells.max_y); ++y)
            for (int z = cell(cells.min_z); z <= cell(cells.max_z); ++z) {
                const BlockPos pos{x, y, z};
                if (!contracts::within_border(pos) || !ctx.world().contains_y(y)) continue;
                const auto state = ctx.block(pos);
                if (!state.is(BlockType::other) || !is_cauldron(state)) continue;
                const bool lava = registry::game_name(*registry::block_of(state.registry_state())) == "lava_cauldron";
                if (!lava && (!burning || result.extinguished)) continue;
                const auto fill = lava ? 3 : layers(state);
                if (!fill || !touches(ctx, pos, state, body, fill, previous)) continue;
                if (lava) {
                    result.in_lava = true;
                } else {
                    result.extinguished = true;
                    if (may_modify) set_block(ctx, pos, after_extinguishing(ctx.bundle().schema.content_release, fill));
                }
            }
    return result;
}

} // namespace circuit::gameplay::detail
