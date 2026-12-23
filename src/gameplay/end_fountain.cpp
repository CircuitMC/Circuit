// SPDX-License-Identifier: AGPL-3.0-only
#include "end_fountain.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/end_spike.hpp>
#include <circuit/gameplay/light.hpp>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::arena {
namespace {
BlockPos shift(BlockPos p, int x, int y, int z) { return {p.x + x, p.y + y, p.z + z}; }

BlockState material(std::string_view name, std::span<const registry::Property> properties = {}) {
    const auto id = registry::find_block(registry::releases().front(), name).value();
    return BlockState::registered(properties.empty() ? registry::block(id).default_state :
                                  registry::state_of(id, properties).value());
}

constexpr std::array<Direction, 4> axes{Direction::north, Direction::east, Direction::south, Direction::west};
constexpr std::array<const char*, 4> names{"north", "east", "south", "west"};

BlockState bars(int x, int y, int z) {
    using end_spike::cage;
    static const auto states = [] {
        std::array<BlockState, 16> out{};
        for (unsigned mask = 0; mask < 16; ++mask) {
            std::array<registry::Property, 5> properties{};
            properties[4] = {"waterlogged", "false"};
            for (unsigned i = 0; i < 4; ++i)
                properties[i] = {names[i], (mask & (1U << i)) ? "true" : "false"};
            out[mask] = material("iron_bars", properties);
        }
        return out;
    }();
    return states[cage(x, y, z - 1) | (cage(x + 1, y, z) << 1) |
                 (cage(x, y, z + 1) << 2) | (cage(x - 1, y, z) << 3)];
}

void replace(RuleContext& ctx, BlockPos p, BlockState state) {
    if (in_world(ctx.world(), p) && ctx.block(p) != state) set_block(ctx, p, state);
}

bool supports(RuleContext& ctx, BlockPos p) {
    for (int dx : {-4, 4})
        for (int dz : {-4, 4})
            if (!ctx.chunk_generation(contracts::chunk_of(shift(p, dx, 0, dz)))) return false;
    return true;
}
} // namespace

std::optional<Fountain> find_fountain(RuleContext& ctx) {
    static const auto rock = material("bedrock"), portal = material("end_portal");
    // Imported vanilla worlds can have an active fountain but no UUID or
    // location. Do not use a lone player-placed portal as proof of a kill.
    const auto match = [&](BlockPos p) -> std::optional<Fountain> {
        if (!supports(ctx, p)) return {};
        for (int h = 0; h < 4; ++h) if (ctx.block(shift(p, 0, h, 0)) != rock) return {};
        bool active = false;
        for (auto face : axes) {
            if (ctx.block(p.relative(face, 3)) != rock) return {};
            if (ctx.block(p.relative(face)) == portal) active = true;
        }
        return Fountain{p, active};
    };
    if (const auto* state = ctx.end_fight(); state && state->portal)
        if (auto found = match(*state->portal)) return found;
    for (int y = 250; y >= 1; --y)
        if (ctx.block({0, y, 0}) == rock)
            if (auto found = match({0, y, 0})) return found;
    return {};
}

BlockPos fountain_site(RuleContext& ctx) {
    static const auto rock = material("bedrock");
    for (int y = 250; y > 0; --y) {
        const auto state = ctx.block({0, y, 0});
        if (state != rock && motion_blocking_no_leaves(state)) return {0, y, 0};
    }
    return {0, 1, 0};
}

void build_fountain(RuleContext& ctx, BlockPos p, bool open, bool egg) {
    static const auto rock = material("bedrock"), stone = material("end_stone"),
                      portal = material("end_portal"), trophy = material("dragon_egg");
    if (!supports(ctx, p)) return;
    for (int x = -3; x <= 3; ++x)
        for (int z = -3; z <= 3; ++z) {
            const int radius2 = x*x + z*z;
            if (radius2 > 12) continue;
            replace(ctx, shift(p, x, -1, z), radius2 <= 6 ? rock : stone);
            const auto floor = radius2 == 0 || radius2 > 6 ? rock : open ? portal : blocks::air();
            replace(ctx, shift(p, x, 0, z), floor);
            for (int dy = 1; dy <= 32; ++dy) {
                const auto at = shift(p, x, dy, z);
                if (radius2 == 0 && dy == 4 && ctx.block(at) == trophy) continue;
                if (radius2 == 1 && dy == 2) continue;
                replace(ctx, at, radius2 == 0 && dy <= 3 ? rock : blocks::air());
            }
        }
    for (unsigned i = 0; i < axes.size(); ++i) {
        const auto torch = material("wall_torch", std::array{registry::Property{"facing", names[i]}});
        replace(ctx, shift(p, 0, 2, 0).relative(axes[i]), torch);
    }
    if (egg) replace(ctx, shift(p, 0, 4, 0), trophy);
}

void place_gateway(RuleContext& ctx, BlockPos center) {
    static const auto rock = material("bedrock"), gateway = material("end_gateway");
    for (int z = -1; z <= 1; ++z)
        for (int y = -2; y <= 2; ++y)
            for (int x = -1; x <= 1; ++x) {
                const int span = std::abs(x) + std::abs(z);
                const auto state = !y && !span ? gateway : y && std::abs(y) + span <= 2 ? rock : blocks::air();
                replace(ctx, shift(center, x, y, z), state);
            }
    if (ctx.block(center) == gateway)
        if (auto* box = ctx.block_entity(center); box && box->gateway) box->gateway.emplace();
}

void next_gateway(RuleContext& ctx, EndFight& fight) {
    if (fight.gateways.empty()) return;
    const int index = fight.gateways.back();
    const double angle = 2.0 * std::numbers::pi * (double(index) / 20 - 1);
    const BlockPos center{int(std::floor(96 * std::cos(angle))), 75, int(std::floor(96 * std::sin(angle)))};
    if (!supports(ctx, center)) return;
    fight.gateways.pop_back();
    ctx.record(contracts::TraceKind::level_event, center, 3000);
    place_gateway(ctx, center);
}

void reset_spike(RuleContext& ctx, unsigned index) {
    static const auto rock = material("bedrock");
    const auto [p, radius, guarded] = end_spike::ring(ctx.end_seed()).at(index);
    for (int z = -10; z <= 10; ++z)
        for (int x = -10; x <= 10; ++x)
            for (int y = -10; y <= 10; ++y)
                replace(ctx, shift(p, x, y, z), blocks::air());
    rebuild_explosion(ctx, {p.x + .5, double(p.y), p.z + .5});
    for (int z = -radius; z <= radius; ++z)
        for (int x = -radius; x <= radius; ++x) {
            const bool solid = x*x + z*z <= radius*radius + 1;
            for (int y = solid ? ctx.world().min_y : 66; y <= p.y + 10; ++y) {
                if (solid && y < p.y) replace(ctx, {p.x+x, y, p.z+z}, blocks::obsidian());
                else if (y >= 66) replace(ctx, {p.x+x, y, p.z+z}, blocks::air());
            }
        }
    if (guarded)
        for (int y = 0; y <= 3; ++y)
            for (int z = -2; z <= 2; ++z)
                for (int x = -2; x <= 2; ++x)
                    if (end_spike::cage(x, y, z)) replace(ctx, shift(p, x, y, z), bars(x, y, z));
    replace(ctx, p, rock);
    crystal_fire(ctx, shift(p, 0, 1, 0));
    Entity gem(EntityKind::end_crystal);
    gem.position = {p.x + .5, p.y + 1., p.z + .5};
    gem.crystal().beam = BlockPos{0, 128, 0};
    gem.crystal().invulnerable = true;
    gem.crystal().yaw = ctx.random_draws([](LevelRandom& random) { return random.next_float() * 360.f; });
    record_spawn(ctx, ctx.spawn_entity(gem), gem);
}
} // namespace circuit::gameplay::detail::arena
