// SPDX-License-Identifier: AGPL-3.0-only
#include "monster_habitat.hpp"
#include <circuit/gameplay/light.hpp>
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::gameplay::spawning {

std::optional<EntityKind> Habitat::draw(int value) const noexcept {
    if (value < 0 || value >= total) return {};
    if (value < zombie) return EntityKind::zombie;
    if (value < zombie + drowned) return EntityKind::drowned;
    value -= zombie + drowned;
    if (value < stray) return EntityKind::stray;
    if (value < stray + bogged) return EntityKind::bogged;
    if (value < 100) return EntityKind::skeleton;
    // Keep all earlier ranges stable. Unsupported species retain
    // their share of the original denominator.
    if (value < 200) return EntityKind::creeper;
    if (value < 300) return EntityKind::spider;
    if (value < 400) return EntityKind::slime;
    if (value < 400 + husk) return EntityKind::husk;
    if (value < 410 + husk) return EntityKind::enderman;
    if (value < 415 + husk) return EntityKind::witch;
    if (value < 415 + husk + infected) return EntityKind::zombie_villager;
    if (lone_slime) return EntityKind::slime;
    return {};
}

Habitat monsters(std::string_view biome) noexcept {
    if (!biome.starts_with("minecraft:")) return {};
    biome.remove_prefix(10);
    // Java biome spawn tables for the two releases. Later additions
    // such as naturally spawning zombie horses do not enter these totals.
    if (biome == "river") return {615, 95, 100, true};
    if (biome == "frozen_river") return {516, 95, 1, true};
    if (biome == "dripstone_caves") return {610, 95, 95};
    if (biome == "desert") return {515, 19, 0, false, 0, 0, 80, 1};
    if (biome == "swamp" || biome == "mangrove_swamp") return {516, 95, 0, false, 0, 30, 0, 5, true};
    if (biome == "snowy_plains" || biome == "ice_spikes") return {515, 95, 0, false, 80};
    if (biome == "old_growth_pine_taiga") return {540, 100, 0, false, 0, 0, 0, 25};
    if (biome == "bamboo_jungle" || biome == "jungle") return {517, 95};
    static constexpr std::string_view oceans[]{
        "cold_ocean", "deep_cold_ocean", "deep_frozen_ocean", "deep_lukewarm_ocean", "deep_ocean",
        "frozen_ocean", "lukewarm_ocean", "ocean", "warm_ocean"
    };
    static constexpr std::string_view ordinary[]{
        "badlands", "beach", "birch_forest", "cherry_grove", "dark_forest",
        "eroded_badlands", "flower_forest", "forest", "frozen_peaks", "grove",
        "jagged_peaks", "lush_caves", "meadow", "old_growth_birch_forest",
        "old_growth_spruce_taiga", "pale_garden", "plains", "savanna", "savanna_plateau",
        "snowy_beach", "snowy_slopes", "snowy_taiga", "sparse_jungle", "stony_peaks",
        "stony_shore", "sunflower_plains", "taiga", "windswept_forest", "windswept_gravelly_hills",
        "windswept_hills", "windswept_savanna", "wooded_badlands"
    };
    static_assert(std::ranges::is_sorted(ordinary) && std::ranges::is_sorted(oceans));
    if (std::ranges::binary_search(oceans, biome)) return {520, 95, 5};
    if (std::ranges::binary_search(ordinary, biome)) return {515, 95};
    return {};
}

bool counts_as_monster(const Entity& body) noexcept {
    if (body.undead_family()) return !body.undead().persistent;
    if (body.has_ground_body())
        return body.kind != EntityKind::iron_golem && body.kind != EntityKind::cat &&
               body.kind != EntityKind::villager && !peaceful_equipped(body.kind) &&
               !body.hostile_mob().persistent &&
               (body.kind != EntityKind::enderman || body.mob().enderman.carried.is_air());
    if (body.kind == EntityKind::endermite)
        return !body.endermite().traits.persistent && !body.animal_display().persistent;
    return false;
}

bool blocks_monster_spawn(const Entity& body) noexcept {
    return body.undead_family() || body.has_ground_body() || body.kind == EntityKind::endermite ||
           animal_species(body.kind) || body.kind == EntityKind::boat || body.kind == EntityKind::minecart;
}

namespace {
std::string_view block_name(BlockState state) {
    const auto raw = physics::registry_state_of(state);
    if (!raw) return {};
    const auto id = registry::block_of(*raw);
    return id ? registry::game_name(*id) : std::string_view{};
}

bool free_cell(BlockState state, bool water, std::string_view release, const physics::Aabb& body) {
    if (state.is_air()) return true;
    if (state.is_unloaded() || is_lava(state) || (!water && detail::holds_water_fluid(state))) return false;
    if (state.is(BlockType::water)) return true;
    const auto name = block_name(state);
    if (name.empty() || name.ends_with("rail") || name == "fire" || name == "soul_fire" ||
        name.ends_with("_pressure_plate") || name == "redstone_wire" || name == "scaffolding" ||
        name == "wither_rose" || name == "sweet_berry_bush" || name == "powder_snow" ||
        name == "nether_portal" || name == "end_portal" || name == "end_gateway") return false;
    return std::ranges::none_of(physics::collision_boxes(state, release), [&](const auto& b) {
        return body.intersects({b.min_x, b.min_y, b.min_z, b.max_x, b.max_y, b.max_z});
    });
}
} // namespace

bool monster_floor(BlockState state, std::string_view release) {
    const auto raw = physics::registry_state_of(state);
    if (!raw || !registry::sturdy_face(*raw, contracts::Direction::up, release)) return false;
    const auto name = block_name(state);
    return !name.empty() && name != "bedrock" && name != "barrier" && name != "glass" &&
           !name.ends_with("_glass") && !name.ends_with("_leaves") && name != "ice" &&
           name != "frosted_ice" && name != "magma_block" && name != "cactus" &&
           name != "scaffolding" && !name.ends_with("copper_grate") && !name.ends_with("_trapdoor");
}

bool spawn_space(RuleContext& ctx, const physics::Aabb& box, bool wet,
                 std::span<const std::uint32_t> avoided, bool allow_lava) {
    const auto shape = ctx.world();
    if (box.min_y < shape.min_y || box.max_y > shape.min_y + shape.height) return false;
    const auto release = ctx.bundle().schema.content_release;
    // Include protruding shapes such as fences below the feet. A floating
    // position can be valid even when natural ground placement would fail.
    const auto low = std::max(shape.min_y, static_cast<int>(std::floor(box.min_y)) - 1);
    for (int x = static_cast<int>(std::floor(box.min_x)); x < box.max_x; ++x) {
        for (int z = static_cast<int>(std::floor(box.min_z)); z < box.max_z; ++z) {
            if (!contracts::within_border(BlockPos{x, low, z})) return false;
            for (int y = low; y < box.max_y; ++y) {
                const auto cell = ctx.block({x, y, z});
                if (cell.is_unloaded()) return false;
                if (!avoided.empty()) {
                    if (const auto raw = physics::registry_state_of(cell))
                        if (const auto block = registry::block_of(*raw);
                            block && std::ranges::binary_search(avoided, *block)) return false;
                }
                if (y + 1 > box.min_y && ((!allow_lava && is_lava(cell)) || (!wet && detail::holds_water_fluid(cell))))
                    return false;
                for (const auto& b : physics::collision_boxes(cell, release))
                    if (box.intersects({x + b.min_x, y + b.min_y, z + b.min_z,
                                        x + b.max_x, y + b.max_y, z + b.max_z})) return false;
            }
        }
    }
    return true;
}

bool patrol_site(RuleContext& ctx, BlockPos feet) {
    if (!contracts::within_border(feet) || !ctx.world().contains_y(feet.y) || feet.y == ctx.world().min_y ||
        !ctx.world().contains_y(feet.y + 1) || !ctx.chunk_generation(contracts::chunk_of(feet)) ||
        ctx.block_light(feet) > 8) return false;
    const auto below = ctx.block(feet.relative(contracts::Direction::down));
    if (!monster_floor(below, ctx.bundle().schema.content_release)) return false;
    const auto cell = ctx.block(feet);
    const auto name = block_name(cell);
    if (name.empty() || name.ends_with("rail") || name == "redstone_wire" || name == "fire" ||
        name == "soul_fire" || name == "snow" || name.ends_with("_pressure_plate") ||
        name == "comparator" || name == "repeater" || name == "wither_rose" ||
        name.ends_with("redstone_torch") || name == "sweet_berry_bush") return false;
    return !motion_blocking_no_leaves(cell);
}

bool monster_site(RuleContext& ctx, EntityKind kind, BlockPos feet, std::span<const physics::Aabb> occupied) {
    const bool magma = kind == EntityKind::magma_cube;
    const bool blaze = kind == EntityKind::blaze;
    const bool flying = blaze || kind == EntityKind::ghast;
    const bool wither = kind == EntityKind::wither_skeleton;
    const bool visitor = kind == EntityKind::enderman;
    const bool nether = ctx.dimension() == contracts::DimensionId::the_nether;
    const bool bone = kind == EntityKind::skeleton;
    if (!visitor && ((!bone && (magma || wither || flying) != nether) || ctx.dimension() == contracts::DimensionId::the_end)) return false;
    const bool archer = skeleton_species(kind) != contracts::SkeletonSpecies::none;
    if (!visitor && !flying && !magma && !archer && kind != EntityKind::zombie &&
        kind != EntityKind::zombie_villager && kind != EntityKind::husk && kind != EntityKind::drowned &&
        kind != EntityKind::creeper && kind != EntityKind::spider && kind != EntityKind::slime &&
        kind != EntityKind::witch && kind != EntityKind::pillager && kind != EntityKind::guardian)
        return false;
    if (!contracts::within_border(feet) || !ctx.world().contains_y(feet.y) || feet.y == ctx.world().min_y ||
        !ctx.world().contains_y(feet.y + 1) || !ctx.chunk_generation(contracts::chunk_of(feet))) return false;
    if ((kind == EntityKind::stray || kind == EntityKind::husk) && ctx.sky_light(feet) < 15) return false;
    // The Nether has no fallback pool. Only explicit population entries
    // can reach this check. A raised ceiling alone is not a fortress.
    if ((wither || ((visitor || bone) && nether)) && ctx.block_light(feet) > 7) return false;
    if (kind == EntityKind::pillager && ctx.block_light(feet) > 8) return false;
    if (blaze && ctx.block_light(feet) > 11) return false;
    const auto wet = kind == EntityKind::drowned || kind == EntityKind::guardian;
    if (kind == EntityKind::guardian &&
        (!ctx.block(feet).is(BlockType::water) || !ctx.block(feet.relative(contracts::Direction::up)).is(BlockType::water)))
        return false;
    const auto release = ctx.bundle().schema.content_release;
    const auto below = ctx.block(feet.relative(contracts::Direction::down));
    const auto here = ctx.block(feet);
    const bool hot_floor = (magma || flying) && block_name(below) == "magma_block";
    if (wet ? !detail::holds_water_fluid(here) || !detail::holds_water_fluid(below) :
              !hot_floor && !monster_floor(below, release))
        return false;
    // A vertical trapdoor leaves room for the centered adult body.
    // Test both cells before drawing the group's age.
    const auto* shape = entity_descriptor(kind);
    const auto body = physics::box_at({.5, 0., .5}, shape->width, shape->height);
    if (!free_cell(here, wet, release, body) ||
        !free_cell(ctx.block(feet.relative(contracts::Direction::up)), wet, release, body.move(0, -1, 0))) return false;
    const auto box = body.move(feet.x, feet.y, feet.z);
    // Check every cell touched by a wide or tall body.
    if ((shape->width > 1.f || shape->height > 2.f) && !spawn_space(ctx, box, false)) return false;
    return std::ranges::none_of(occupied, [&](const auto& other) { return box.intersects(other); });
}

// Java Edition slime chunks use the world seed. Preserve the signed
// 32-bit polynomial terms even for coordinates far outside the spawn
// area, without invoking C++ signed overflow.
bool slime_chunk(std::uint64_t world, ChunkPos chunk) noexcept {
    const auto x = static_cast<std::uint32_t>(chunk.x);
    const auto z = static_cast<std::uint32_t>(chunk.z);
    const auto term = [](std::uint32_t v) {
        return static_cast<std::uint64_t>(std::bit_cast<std::int32_t>(v));
    };
    const auto mixed = world + term(x * x * 4987142u) + term(x * 5947611u) +
                       term(z * z) * 4392871ULL + term(z * 389711u);
    LevelRandom stream{std::bit_cast<std::int64_t>(mixed ^ 987234911ULL)};
    return stream.next_int(10) == 0;
}

bool dark_enough(int block, int sky, int darken, int sky_draw, int local_draw) noexcept {
    return block == 0 && sky <= sky_draw && std::max(0, sky - darken) <= local_draw;
}

} // namespace circuit::gameplay::spawning
