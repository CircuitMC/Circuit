// SPDX-License-Identifier: AGPL-3.0-only
#include "fishing_loot.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail {
namespace {

// The eligible weights apply to each pool independently. Zero-weight
// entries do not affect the draw or turn an only choice into a lottery.
template<class Entry>
const Entry* roll(const std::vector<Entry>& entries, LevelRandom& random, std::int32_t luck,
                  bool open_water, std::string_view biome) {
    const auto weight = [&](const GameData::FishingEntry& e) -> std::int64_t {
        if ((e.open_water && !open_water) ||
            (!e.biomes.empty() && std::ranges::find(e.biomes, biome) == e.biomes.end())) return 0;
        return std::max<std::int64_t>(0, e.weight + static_cast<std::int64_t>(e.quality) * luck);
    };
    const Entry* candidate = nullptr;
    std::int32_t total = 0;
    std::size_t count = 0;
    for (const auto& e : entries) {
        const auto w = weight(e);
        if (!w) continue;
        if (w > std::numeric_limits<std::int32_t>::max() - total) return nullptr;
        candidate = &e;
        total += static_cast<std::int32_t>(w);
        ++count;
    }
    if (count <= 1) return candidate;
    auto at = static_cast<std::int64_t>(random.next_int(total));
    for (const auto& e : entries)
        if ((at -= weight(e)) < 0) return &e;
    return nullptr;
}

} // namespace

std::optional<contracts::ItemStack> fishing_loot(const GameData& data, LevelRandom& random, std::int32_t luck,
                                               bool open_water, std::string_view biome) {
    const auto* group = roll(data.fishing.pools, random, luck, open_water, biome);
    if (!group) return {};
    const auto* drop = roll(group->items, random, luck, open_water, biome);
    if (!drop) return {};
    auto result = drop->stack;
    if (drop->damage_fraction) {
        const auto [lo, hi] = *drop->damage_fraction;
        const auto durability = items::max_damage(result);
        if (durability <= 0 || durability > 65535 || !(lo >= 0 && hi <= 1 && lo <= hi)) return {};
        const auto remaining = lo < hi ? lo + random.next_float() * (hi - lo) : lo;
        result.damage = static_cast<std::uint16_t>(std::floor((1.f - remaining) * static_cast<float>(durability)));
    }
    if (drop->enchant_levels && !enchant_fishing_loot(data, random, result, drop->enchant_levels)) return {};
    return result;
}

} // namespace circuit::gameplay::detail
