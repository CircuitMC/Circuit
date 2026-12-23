// SPDX-License-Identifier: AGPL-3.0-only
#include "precipitation.hpp"
#include <circuit/gameplay/biome_weather.hpp>
#include "internal.hpp"
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/temperature.hpp>
#include <algorithm>
#include <array>
#include <string>

namespace circuit::gameplay::detail::climate {
// Height of the first cell above a movement-blocking block or fluid.
// column_top skips the unoccupied part of the column, including empty
// sections. A plant or wire above the surface does not raise it.
std::optional<int> surface(RuleContext& ctx, BlockPos pos) {
    auto top = ctx.column_top(pos.x, pos.z);
    if (!top) return {};
    for (pos.y = *top; pos.y >= ctx.world().min_y; --pos.y)
        if (motion_blocking(ctx.block(pos))) return pos.y + 1;
    return ctx.world().min_y;
}

Form form(RuleContext& ctx, BlockPos sample, BlockPos pos) {
    const auto biome = ctx.biome_at(sample);
    return form(biome, pos, ctx.overworld_sea_level(), ctx.overworld_weather(biome));
}

Form form(std::string_view biome, BlockPos pos, int sea_level, const BiomeWeather* weather) {
    if (weather) {
        if (!weather->precipitation) return Form::none;
        return weather->cold(pos.x, pos.y, pos.z, sea_level) ? Form::snow : Form::rain;
    }
    if (!biome.starts_with("minecraft:")) return Form::none;
    biome.remove_prefix(10);
    // Configuration registry observations for both supported releases.
    // Biomes without precipitation have no entry.
    struct Profile {
        std::string_view biome;
        float base;
        bool ocean{};
    };
    static constexpr Profile profiles[]{
        {"bamboo_jungle", 0.95f}, {"beach", 0.8f}, {"birch_forest", 0.6f}, {"cherry_grove", 0.5f},
        {"cold_ocean", 0.5f}, {"dark_forest", 0.7f}, {"deep_cold_ocean", 0.5f}, {"deep_dark", 0.8f},
        {"deep_frozen_ocean", 0.5f, true}, {"deep_lukewarm_ocean", 0.5f}, {"deep_ocean", 0.5f},
        {"dripstone_caves", 0.8f}, {"flower_forest", 0.7f}, {"forest", 0.7f}, {"frozen_ocean", 0.0f, true},
        {"frozen_peaks", -0.7f}, {"frozen_river", 0.0f}, {"grove", -0.2f}, {"ice_spikes", 0.0f},
        {"jagged_peaks", -0.7f}, {"jungle", 0.95f}, {"lukewarm_ocean", 0.5f}, {"lush_caves", 0.5f},
        {"mangrove_swamp", 0.8f}, {"meadow", 0.5f}, {"mushroom_fields", 0.9f}, {"ocean", 0.5f},
        {"old_growth_birch_forest", 0.6f}, {"old_growth_pine_taiga", 0.3f},
        {"old_growth_spruce_taiga", 0.25f}, {"pale_garden", 0.7f}, {"plains", 0.8f}, {"river", 0.5f},
        {"snowy_beach", 0.05f}, {"snowy_plains", 0.0f}, {"snowy_slopes", -0.3f}, {"snowy_taiga", -0.5f},
        {"sparse_jungle", 0.95f}, {"stony_peaks", 1.0f}, {"stony_shore", 0.2f}, {"sunflower_plains", 0.8f},
        {"swamp", 0.8f}, {"taiga", 0.25f}, {"warm_ocean", 0.5f}, {"windswept_forest", 0.2f},
        {"windswept_gravelly_hills", 0.2f}, {"windswept_hills", 0.2f},
    };
    static_assert(std::ranges::is_sorted(profiles, {}, &Profile::biome));
    const auto it = std::ranges::lower_bound(profiles, biome, {}, &Profile::biome);
    if (it == std::end(profiles) || it->biome != biome) return Form::none;
    const auto base = it->ocean && temperature::ocean_patch(pos.x, pos.z) ? .2f : it->base;
    const auto offset = pos.y <= sea_level + 17 ? 0.f : temperature::offset(pos.x, pos.z);
    return temperature::cold(base, sea_level, pos.y, offset) ? Form::snow : Form::rain;
}

bool rain_at(RuleContext& ctx, BlockPos pos) {
    if (ctx.bundle().rules->id != contracts::portal_rules || ctx.dimension() != contracts::DimensionId::overworld ||
        !ctx.sky().raining ||
        !ctx.world().contains_y(pos.y) || !contracts::within_border(pos)) return false;
    const auto top = surface(ctx, pos);
    return top && pos.y >= *top && form(ctx, pos, pos) == Form::rain;
}

namespace {
std::string_view block_name(BlockState block) {
    if (!block.is(BlockType::other)) return {};
    const auto id = registry::block_of(block.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

int digit(BlockState state, std::string_view property) {
    for (const auto& [key, value] : registry::properties(state.registry_state()))
        if (key == property && value.size() == 1) return value[0] - '0';
    return 0;
}

BlockState layer(std::string_view release, std::string_view name, std::string_view key, int count) {
    const auto id = registry::find_block(release, name).value();
    const std::array props{registry::Property{std::string(key), std::to_string(count)}};
    return BlockState::registered(registry::state_of(id, props).value());
}

// A surface source can freeze in clear weather. Waterlogged neighbors,
// underwater plants and flowing water also count as wet on the four sides.
void freeze(RuleContext& ctx, BlockPos pos) {
    if (ctx.block_light(pos) >= 10) return;
    const auto biome = ctx.biome_at(pos);
    if (const auto* weather = ctx.overworld_weather(biome)) {
        if (!weather->cold(pos.x, pos.y, pos.z, ctx.overworld_sea_level())) return;
    } else if (form(biome, pos, ctx.overworld_sea_level()) != Form::snow) return;
    for (auto d : contracts::horizontal_directions) {
        const auto side = ctx.block(pos.relative(d));
        if (side.is_unloaded() || holds_water_fluid(side)) continue;
        const auto ice = registry::find_block(ctx.bundle().schema.content_release, "ice").value();
        set_block(ctx, pos, BlockState::registered(registry::block(ice).default_state));
        return;
    }
}

void accumulate(RuleContext& ctx, BlockPos pos) {
    const auto limit = std::min(8, ctx.game_rule("snowAccumulationHeight"));
    if (limit <= 0 || ctx.block_light(pos) >= 10) return;
    const auto cell = ctx.block(pos);
    if (!cell.is_air() && block_name(cell) != "snow") return;
    const auto depth = cell.is_air() ? 0 : digit(cell, "layers");
    if (depth >= limit) return;
    const auto snow = layer(ctx.bundle().schema.content_release, "snow", "layers", depth + 1);
    if (supported_at(ctx, pos, snow)) set_block(ctx, pos, snow);
}

// Empty cauldrons accept either form of precipitation. A filled one
// accepts more of the same kind, one level per successful roll.
void collect(RuleContext& ctx, BlockPos pos, BlockState state, Form weather) {
    const auto current = block_name(state);
    const auto name = weather == Form::rain ? "water_cauldron" : "powder_snow_cauldron";
    if (current != "cauldron" && current != name) return;
    const int fill = current == "cauldron" ? 0 : digit(state, "level");
    if (fill >= 3 || ctx.random_float() >= (weather == Form::rain ? .05f : .1f)) return;
    set_block(ctx, pos, layer(ctx.bundle().schema.content_release, name, "level", fill + 1));
}
} // namespace

void check(RuleContext& ctx, ChunkPos chunk, std::uint32_t pick) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules)
        return;
    BlockPos ground{chunk.x * 16 + int((pick >> 2) & 15), 0, chunk.z * 16 + int((pick >> 10) & 15)};
    const auto top = surface(ctx, ground);
    if (!top || *top <= ctx.world().min_y) return;
    ground.y = *top - 1;
    const auto block = ctx.block(ground);
    if (block == blocks::water_source()) freeze(ctx, ground);

    if (!ctx.sky().raining) return;
    const auto above = ground.relative(Direction::up);
    const auto weather = form(ctx, ctx.world().contains_y(above.y) ? above : ground, above);
    if (weather == Form::none) return;
    if (weather == Form::snow && ctx.world().contains_y(above.y)) accumulate(ctx, above);
    if (is_cauldron(block)) collect(ctx, ground, block, weather);
}
} // namespace circuit::gameplay::detail::climate
