// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/sequence_hash.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
struct Destination {
    std::string_view symbol, tag, label;
    std::int32_t color{10066329};
};
constexpr Destination sites[]{
    {"village_plains", "plains_village", "village_plains"},
    {"village_desert", "desert_village", "village_desert"},
    {"village_savanna", "savanna_village", "village_savanna"},
    {"village_snowy", "snowy_village", "village_snowy"},
    {"village_taiga", "taiga_village", "village_taiga"},
    {"jungle_temple", "jungle_explorer", "explorer_jungle"},
    {"swamp_hut", "swamp_explorer", "explorer_swamp"},
    {"mansion", "woodland_explorer", "mansion", 5393476},
    {"monument", "ocean_explorer", "monument", 3830373},
    {"trial_chambers", "trial_chambers", "trial_chambers", 12741452},
};
} // namespace

void outline_chart(RuleContext& ctx, MapData& map) {
    if (!ctx.data() || ctx.data()->water_on_maps.empty() || map.scale > max_map_scale || map.colors.size() != map_pixels) return;
    const auto& water = ctx.data()->water_on_maps;
    std::array<bool, map_pixels> wet{};
    constexpr int side = map_side;
    const auto stride = 1 << map.scale;
    for (int z = 0; z < side; ++z) for (int x = 0; x < side; ++x) {
        const BlockPos pixel{map.x_center + (x - side / 2) * stride, 0, map.z_center + (z - side / 2) * stride};
        wet[z * side + x] = water.contains(ctx.biome_at(pixel));
    }
    // The one-pixel border stays blank. Water and the exposed bank
    // use different palettes. Only deep water receives a wave pattern.
    constexpr std::uint8_t wave[]{60, 61, 62, 61, 60};
    for (int z = 1; z < side - 1; ++z) {
        const int offset = static_cast<int>(7. * std::sin(double(z)));
        for (int x = 1; x < side - 1; ++x) {
            const int i = z * side + x;
            const auto n = wet[i - side - 1] + wet[i - side] + wet[i - side + 1] + wet[i - 1] +
                           wet[i + 1] + wet[i + side - 1] + wet[i + side] + wet[i + side + 1];
            if (!wet[i]) map.colors[i] = n >= 4 ? 105 : n ? 107 : 0;
            else if (n < 8) map.colors[i] = n >= 6 ? 61 : n >= 2 ? 60 : 63;
            else if (!(z & 1)) map.colors[i] = wave[(x + offset) / 8 % 5];
        }
    }
}

void LootCharts::bind(RewardContext& environment, RuleContext& ctx, BlockPos origin, std::size_t prior) {
    environment.position = origin;
    environment.dimension = ctx.dimension();
    environment.discard_treasure_maps = [this] { sites_.clear(); };
    environment.treasure_map = [this, &ctx, origin, prior]() -> std::optional<contracts::ComponentPatch> {
        const auto* data = ctx.data();
        const auto remaining = static_cast<std::size_t>(std::int64_t{INT32_MAX} - ctx.last_map_id());
        if (!data || !data->explorer_map || prior >= remaining || sites_.size() >= remaining - prior) return {};
        const auto tags = data->map_targets.find("treasure");
        if (tags == data->map_targets.end()) return {};
        const auto target = ctx.map_target(origin, tags->second, false);
        if (!target) return {};
        const auto next = static_cast<std::int32_t>(std::int64_t{ctx.last_map_id()} + 1 +
                                                   static_cast<std::int64_t>(prior + sites_.size()));
        auto patch = data->explorer_map(next, -1, {}, target->point, "minecraft:red_x");
        if (!patch || patch->empty()) return {};
        sites_.emplace_back(next, target->point);
        return patch;
    };
}

std::vector<contracts::ItemStack> LootCharts::open(RuleContext& ctx, const DeferredLoot& loot, std::size_t capacity,
                                                   const RewardContext& environment, const RandomSequence* after) {
    if (loot.seed) return bonus_contents(ctx.data(), loot, capacity, &environment);
    shared_ = Shared{shared_sequence(ctx.data(), loot), {}, {ctx.preview_level_random(), {}}};
    if (!shared_->key.empty()) {
        shared_->hash = sequence_id_hash(shared_->key);
        shared_->next.named = after ? *after : ctx.preview_random_sequence(shared_->key, shared_->hash);
    }
    return reward_contents(ctx.data(), loot, capacity, shared_->next, &environment);
}

void LootCharts::publish(RuleContext& ctx) const {
    if (shared_) {
        const auto& [key, hash, next] = *shared_;
        if (next.named) ctx.random_sequence(key, hash) = *next.named;
        else if (next.level.draws() != ctx.preview_level_random().draws())
            ctx.random_draws([&](LevelRandom& stream) { stream = next.level; return true; });
    }
    for (const auto& [id, pos] : sites_) {
        if (std::int64_t{ctx.last_map_id()} + 1 != id) throw std::logic_error("stale treasure chart plan");
        MapData map;
        map.dimension = ctx.dimension();
        map.scale = 1;
        map.x_center = map_center(pos.x, map.scale);
        map.z_center = map_center(pos.z, map.scale);
        map.unlimited_tracking = true;
        outline_chart(ctx, map);
        ctx.add_map(std::move(map));
    }
}

std::optional<contracts::ComponentPatch> explorer_chart(RuleContext& ctx, BlockPos origin,
                                                         std::string_view symbol) {
    const auto* data = ctx.data();
    if (!data || !data->explorer_map || ctx.last_map_id() == INT32_MAX) return {};
    const auto dest = std::ranges::find(sites, symbol, &Destination::symbol);
    if (dest == std::end(sites)) return {};
    const auto names = data->map_targets.find(dest->tag);
    if (names == data->map_targets.end()) return {};
    const auto site = ctx.map_target(origin, names->second);
    if (!site) return {};
    const auto number = ctx.last_map_id() + 1;
    auto patch = data->explorer_map(number, dest->color, "filled_map." + std::string(dest->label),
                                    site->point, "minecraft:" + std::string(symbol));
    if (!patch || patch->empty()) return {};
    MapData map;
    map.dimension = ctx.dimension();
    map.scale = 2;
    map.x_center = map_center(site->point.x, map.scale);
    map.z_center = map_center(site->point.z, map.scale);
    map.unlimited_tracking = true;
    outline_chart(ctx, map);
    // A failed tag lookup or component conversion must never burn a site
    // or a map number. No other rule runs between these two publications.
    if (!ctx.claim_map_target(*site)) return {};
    ctx.add_map(std::move(map));
    return patch;
}
} // namespace circuit::gameplay::detail
