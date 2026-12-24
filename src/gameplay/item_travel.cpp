// SPDX-License-Identifier: AGPL-3.0-only
#include "item_travel.hpp"
#include "portal_item.hpp"
#include "internal.hpp"
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
using contracts::DimensionId;
namespace {
constexpr BlockPos platform{100, 48, 0};
constexpr std::int32_t cooldown = 300;

} // namespace

BlockState end_portal_block() {
    static const auto portal = [] {
        const auto id = registry::find_block(registry::releases().front(), "end_portal").value();
        return BlockState::registered(registry::block(id).default_state);
    }();
    return portal;
}

namespace {
// Examine only a thin band around the path. Each piece moves by at
// most one cell per axis. The exact test always uses the original
// endpoints so a subdivision cannot introduce a contact of its own.
bool segment_hits(RuleContext& ctx, Vec3 begin, Vec3 end, std::optional<BlockPos>& gate) {
    const Vec3 delta{end.x - begin.x, end.y - begin.y, end.z - begin.z};
    const auto longest = std::max({std::abs(delta.x), std::abs(delta.y), std::abs(delta.z)});
    const auto parts = std::max(1, static_cast<int>(std::ceil(longest)));
    const auto portal = end_portal_block();
    auto a = begin;
    for (int n = 1; n <= parts; ++n) {
        const auto u = static_cast<double>(n) / parts;
        const auto b = n == parts ? end : Vec3{begin.x + delta.x * u, begin.y + delta.y * u, begin.z + delta.z * u};
        const auto low = contracts::block_of({std::min(a.x, b.x) - 0.125, std::min(a.y, b.y), std::min(a.z, b.z) - 0.125});
        const auto high = contracts::block_of({std::max(a.x, b.x) + 0.125, std::max(a.y, b.y) + 0.25, std::max(a.z, b.z) + 0.125});
        for (int y = low.y; y <= high.y; ++y) {
            if (!ctx.world().contains_y(y)) continue;
            for (int z = low.z; z <= high.z; ++z)
                for (int x = low.x; x <= high.x; ++x) {
                    const BlockPos p{x, y, z};
                    const auto state = ctx.block(p);
                    if (state.is_air()) continue;
                    if (ctx.dimension() != DimensionId::the_nether && state == portal &&
                        touches_end_portal(p, begin, end, ItemPath::straight)) return true;
                    if (ctx.dimension() != DimensionId::the_end && is_nether_portal(state) &&
                        touches_nether_cell(p, begin, end, ctx.bundle().protocol == 772)) {
                        gate = p;
                        return true;
                    }
                }
        }
        a = b;
    }
    return false;
}

bool contact(RuleContext& ctx, Vec3 a, Vec3 b, std::optional<BlockPos>& gate) {
    const auto path = ctx.bundle().protocol == 769 ? ItemPath::straight : ItemPath::separate_axes;
    return item_path(a, b, path, [&](Vec3 from, Vec3 to) { return segment_hits(ctx, from, to, gate); });
}
} // namespace

bool transferring_item(const RuleContext& ctx, const Entity& e) {
    if (ctx.bundle().rules->id != contracts::portal_rules || e.kind != EntityKind::item || e.last_tick == ctx.now())
        return false;
    const auto& visit = e.item().portal;
    return visit.waiting() && visit.accepts(ctx.dimension());
}

void item_portal_turn(RuleContext& ctx, Entity& item, Vec3 start) {
    auto& state = item.item().portal;
    if (state.cooldown) --state.cooldown;
    std::optional<BlockPos> gate;
    if (!contact(ctx, start, item.position, gate)) return;
    if (state.cooldown) state.cooldown = cooldown;
    else if (gate) state.nether_entry = gate;
    else if (ctx.dimension() == DimensionId::the_end) state.returning = true;
    else state.pending = true;
}

namespace {
void reserve_destination(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits,
                         DimensionId destination, contracts::ChunkPos target) {
    constexpr auto type = contracts::TicketType::portal;
    constexpr std::uint8_t level = 30;
    // The server reserves 1 for spawn and starts its session ids at 1000.
    std::uint32_t id = 2;
    for (const auto& t : tickets.list()) {
        if (t.id == id) {
            if (id == UINT32_MAX) throw std::overflow_error("portal ticket id exhausted");
            ++id;
        }
        if (t.dimension != destination || t.type != type || t.center != target || t.radius || t.level != level)
            continue;
        if (!t.expires || (t.expires > now && t.expires - now >= cooldown)) return;
        id = t.id;
        tickets.remove(id).value();
        break;
    }
    tickets.add({id, target, 0, type, level, cooldown}, destination, now, limits).value();
}
} // namespace

contracts::BorderEdges arrival_border(const RuleContext& ctx, DimensionId target) {
    return ctx.bundle().rules->id == contracts::portal_rules ? contracts::edges(ctx.world_border(), target) : contracts::BorderEdges{};
}

NetherTrip plan_trip(RuleContext& ctx, const Entity& item) {
    const auto entry = item.item().portal.nether_entry.value();
    const auto dest = ctx.dimension() == DimensionId::the_nether ? DimensionId::overworld : DimensionId::the_nether;
    return {nether_opening(entry, [&](BlockPos p) { return ctx.block(p); }), 
            PortalSearch(dest, item.position, arrival_border(ctx, dest))};
}

void request_gate_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits,
                         DimensionId target, const PortalSearch& search) {
    reserve_destination(tickets, now, limits, target, contracts::chunk_of(search.nearest().value_or(search.target())));
}

NetherOpening gate_exit(RuleContext& ctx, const NetherTrip& trip) {
    std::optional<NetherOpening> to;
    if (const auto p = trip.search.nearest()) to = nether_opening(*p, [&](BlockPos cell) { return ctx.block(cell); });
    if (!to) {
        const auto along = trip.source ? trip.source->along : Direction::east;
        to = build_nether_gate(ctx, trip.search.target(), along);
    }
    return *to;
}

void finish_trip(RuleContext& ctx, Entity& item, const NetherTrip& trip) {
    nether_arrival(item, trip.source, gate_exit(ctx, trip));
}

void request_end_platform(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits) {
    reserve_destination(tickets, now, limits, DimensionId::the_end, contracts::chunk_of(platform));
}

void request_return_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits, BlockPos spawn,
                           DimensionId level) {
    reserve_destination(tickets, now, limits, level, contracts::chunk_of(spawn));
}

void place_end_platform(RuleContext& ctx) {
    for (int y = 0; y < 4; ++y)
        for (int z = -2; z <= 2; ++z)
            for (int x = -2; x <= 2; ++x) {
                const BlockPos p{platform.x + x, platform.y + y, platform.z + z};
                const auto before = ctx.block(p);
                if (before.is_unloaded()) throw std::logic_error("missing End arrival column");
                const auto after = y ? blocks::air() : blocks::obsidian();
                if (before == after) continue;
                if (ctx.bundle().protocol == 772 && !before.is_air()) {
                    ctx.record(contracts::TraceKind::level_event, p, 2001, before.raw());
                    if (ctx.game_rule("doTileDrops"))
                        for (auto& stack : block_drops(ctx, p, before, {}, true)) pop_resource(ctx, p, std::move(stack));
                }
                set_block(ctx, p, after);
            }
}

void end_arrival(Entity& item) {
    auto& data = item.item();
    // Round the angle only after converting to radians. Rounding the
    // conversion factor first selects a different cell near table edges.
    const float turn = std::fmod(data.rotation.yaw, 360.0f) - 90.0f;
    const auto angle = static_cast<float>(turn * std::numbers::pi / 180.0);
    const double c = table_cos(angle), s = table_sin(angle);
    const auto v = item.velocity;
    item.velocity = {v.x * c + v.z * s, v.y, v.z * c - v.x * s};
    item.position = {platform.x + 0.5, platform.y + 2., platform.z + 0.5};
    item.fall_distance = 0.;
    item.on_ground = false;
    data.rotation.yaw = 90.f;
    data.portal = {false, cooldown};
}

void return_arrival(RuleContext& ctx, Entity& item, BlockPos spawn, float heading) {
    const auto surface = ctx.column_top(spawn.x, spawn.z);
    if (!surface) throw std::logic_error("missing return column");
    // The newer release adds the saved heading to the incoming yaw and
    // rotates the horizontal velocity about the vertical axis.
    if (ctx.bundle().protocol == 772 && heading != 0.f) {
        const auto turn = std::fmod(heading, 360.f);
        const auto angle = static_cast<float>(-turn * std::numbers::pi / 180.0);
        const double c = table_cos(angle), s = table_sin(angle);
        const auto v = item.velocity;
        item.velocity = {v.x * c + v.z * s, v.y, v.z * c - v.x * s};
        item.item().rotation.yaw += turn; // The resulting yaw need not be in a single revolution.
    }
    // Resolve the motion-blocking height without leaves. An empty
    // column lands at the dimension minimum, independent of saved Y.
    int y = *surface;
    while (y >= ctx.world().min_y && !motion_blocking_no_leaves(ctx.block({spawn.x, y, spawn.z}))) --y;
    item.position = {spawn.x + 0.5, y + 1., spawn.z + 0.5};
    item.fall_distance = 0.;
    item.on_ground = false;
    item.item().portal = {false, cooldown};
}

void record_arrival(RuleContext& ctx, const Entity& item) { record_spawn(ctx, item.id, item); }

} // namespace circuit::gameplay::detail
