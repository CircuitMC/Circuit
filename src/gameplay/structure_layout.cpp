// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/structure_layout.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <array>
#include <stdexcept>

namespace circuit::gameplay {
namespace {
using contracts::ChunkPos;
using contracts::valid_storage_id;
using Pattern = StructureSet::Pattern;
using Frequency = StructureSet::Frequency;

constexpr bool in_world(ChunkPos pos) noexcept {
    constexpr auto edge = contracts::world_border / 16;
    return -edge <= pos.x && pos.x < edge && -edge <= pos.z && pos.z < edge;
}

constexpr int floor_div(int value, int divisor) noexcept {
    const auto q = value / divisor;
    return q - (value % divisor < 0);
}

// Region coordinates, not block coordinates. The seed shifts are observable
// by moving a flat swamp query one 32-chunk region along each axis.
LevelRandom region_random(std::uint64_t seed, ChunkPos region, std::uint32_t salt) noexcept {
    const auto x = static_cast<std::uint64_t>(region.x) * 341873128712ULL;
    const auto z = static_cast<std::uint64_t>(region.z) * 132897987541ULL;
    return LevelRandom(std::bit_cast<std::int64_t>(seed + x + z + salt));
}

bool frequent(const StructureSet& set, std::uint64_t seed, ChunkPos pos) noexcept {
    if (set.frequency >= 1) return true;
    if (set.frequency <= 0) return false;
    switch (set.reduction) {
    case Frequency::standard:
        return region_random(seed, pos, set.salt).next_float() < set.frequency;
    case Frequency::outpost: {
        const auto cell = static_cast<std::uint32_t>(pos.x >> 4) ^ (static_cast<std::uint32_t>(pos.z >> 4) << 4);
        LevelRandom sample(std::bit_cast<std::int64_t>(seed) ^ std::bit_cast<std::int32_t>(cell));
        (void)sample.next_int();
        const auto divisor = 1.f / set.frequency;
        return sample.next_int(divisor >= 0x1p31f ? INT32_MAX : static_cast<int>(divisor)) == 0;
    }
    case Frequency::treasure:
        return region_random(seed, pos, 10387320).next_float() < set.frequency;
    case Frequency::mineshaft:
        return StructureLayout::start_random(seed, pos).next_double() < set.frequency;
    }
    return false;
}

bool ids(std::vector<std::string>& names) {
    if (names.size() > 4096 || !std::ranges::all_of(names, valid_storage_id)) return false;
    std::ranges::sort(names);
    return std::ranges::adjacent_find(names) == names.end();
}

bool valid(StructureSet& set) {
    if (!valid_storage_id(set.name) || !std::isfinite(set.frequency) || set.frequency < 0 || set.frequency > 1 ||
        set.salt > INT32_MAX || set.reduction > Frequency::mineshaft || set.pattern > Pattern::concentric ||
        set.members.empty() || set.members.size() > 256 || set.exclusion_radius > 16 ||
        (set.exclude.empty() != (set.exclusion_radius == 0))) return false;
    for (const auto v : {set.locate_offset.x, set.locate_offset.y, set.locate_offset.z})
        if (v < -16 || v > 16) return false;
    std::uint32_t remaining = INT32_MAX;
    for (auto& entry : set.members) {
        if (!valid_storage_id(entry.name) || !ids(entry.biomes) || !entry.weight || entry.weight > remaining)
            return false;
        remaining -= entry.weight;
    }
    if (set.pattern == Pattern::concentric)
        return !set.spacing && !set.separation && set.count > 0 && set.count <= 4095 && set.spread > 0 &&
               set.spread <= 1023 && set.distance > 0 && set.distance <= 1023 && ids(set.preferred);
    return set.spacing <= 4096 && set.spacing > set.separation && set.preferred.empty() &&
           !set.distance && !set.spread && !set.count;
}

ChunkPos preferred(ChunkPos center, const StructureSet& set, LevelRandom local, const StructureLayout::BiomeAt& biome,
                   bool fixed) {
    if (set.preferred.empty()) return center;
    if (fixed) {
        // 34 sites of eight recorded worlds, flat and with a single biome.
        if (!std::ranges::binary_search(set.preferred, biome(0, 0, 0))) return center;
        constexpr int reach = 112;
        const int x = center.x * 16 + 8 - reach + local.next_int(2 * reach + 1);
        const int z = center.z * 16 + 8 - reach + local.next_int(2 * reach + 1);
        return {x >> 4, z >> 4};
    }
    int count = 0;
    auto result = center;
    // Probe a 112-block square radius in quart space. Reservoir selection
    // gives each preferred sample equal weight, including repeated biomes.
    for (int z = center.z * 4 + 2 - 28; z <= center.z * 4 + 2 + 28; ++z) {
        for (int x = center.x * 4 + 2 - 28; x <= center.x * 4 + 2 + 28; ++x) {
            if (std::ranges::binary_search(set.preferred, biome(x, 0, z)) &&
                (++count == 1 || local.next_int(count) == 0)) result = {x >> 2, z >> 2};
        }
    }
    return result;
}

std::vector<ChunkPos> concentric(const StructureSet& set, std::uint64_t seed, const StructureLayout::BiomeAt& biome,
                                 bool fixed) {
    constexpr auto tau = 2. * std::numbers::pi;
    LevelRandom cursor(std::bit_cast<std::int64_t>(seed));
    auto angle = cursor.next_double() * tau;
    int ring = 0, placed = 0, spread = set.spread;
    std::vector<ChunkPos> result;
    result.reserve(set.count);
    const auto rounded = [](double x) { return static_cast<int>(std::floor(x + .5)); };
    for (int i = 0; i < set.count; ++i) {
        const auto radius = set.distance * (4. + ring * 6.) + (cursor.next_double() - .5) * set.distance * 2.5;
        const ChunkPos center{rounded(std::cos(angle) * radius), rounded(std::sin(angle) * radius)};
        const auto chosen = preferred(center, set, LevelRandom(cursor.next_long()), biome, fixed);
        if (in_world(chosen)) result.push_back(chosen);
        angle += tau / spread;
        if (++placed == spread) {
            ++ring;
            placed = 0;
            spread = std::min(spread + 2 * spread / (ring + 1), set.count - i);
            angle += cursor.next_double() * tau;
        }
    }
    return result;
}
} // namespace

bool StructureSet::Member::allows(std::string_view biome) const {
    return std::ranges::binary_search(biomes, biome);
}

std::optional<StructureSet::ChunkPos> StructureSet::candidate(std::uint64_t seed, ChunkPos pos) const {
    if (!in_world(pos) || pattern >= Pattern::concentric || spacing <= separation) return {};
    const ChunkPos region{floor_div(pos.x, spacing), floor_div(pos.z, spacing)};
    auto sequence = region_random(seed, region, salt);
    const auto draw = [&] {
        const auto a = sequence.next_int(spacing - separation);
        return pattern == Pattern::linear ? a : (a + sequence.next_int(spacing - separation)) / 2;
    };
    const ChunkPos result{region.x * spacing + draw(), region.z * spacing + draw()};
    if (!in_world(result)) return {};
    return result;
}

contracts::BlockPos StructureSet::locate(ChunkPos start) const {
    const auto shifted = [](int c, int delta) {
        const auto value = std::int64_t{c} * 16 + delta;
        if (value < INT32_MIN || value > INT32_MAX) throw std::out_of_range("structure locate position");
        return static_cast<int>(value);
    };
    return {shifted(start.x, locate_offset.x), locate_offset.y, shifted(start.z, locate_offset.z)};
}

LevelRandom StructureLayout::start_random(std::uint64_t seed, ChunkPos pos) noexcept {
    LevelRandom cursor(std::bit_cast<std::int64_t>(seed));
    const auto x = static_cast<std::uint64_t>(cursor.next_long()) * static_cast<std::uint64_t>(pos.x);
    const auto z = static_cast<std::uint64_t>(cursor.next_long()) * static_cast<std::uint64_t>(pos.z);
    return LevelRandom(std::bit_cast<std::int64_t>(seed ^ x ^ z));
}

std::expected<StructureLayout::Handle, std::string> StructureLayout::compile(
    std::uint64_t seed, contracts::DimensionId dimension, std::vector<StructureSet> sets, const BiomeAt& source,
    const Rings& rings) {
    if (static_cast<unsigned>(dimension) >= contracts::dimension_count || sets.size() > StructureSettings::max_sets)
        return std::unexpected("invalid structure layout");
    auto result = std::shared_ptr<StructureLayout>(new StructureLayout);
    result->seed_ = seed;
    result->dimension_ = dimension;
    result->cache_.resize(sets.size());
    std::map<std::string_view, std::size_t> names;
    std::size_t rings_left = 4096, entries_left = 8192, biomes_left = 131072;
    for (std::size_t i = 0; i < sets.size(); ++i) {
        auto& set = sets[i];
        if (!valid(set) || !names.emplace(set.name, i).second || set.count > rings_left ||
            set.members.size() > entries_left || (!set.preferred.empty() && !source))
            return std::unexpected("invalid structure placement " + set.name);
        rings_left -= set.count;
        entries_left -= set.members.size();
        for (const auto& entry : set.members) {
            if (entry.biomes.size() > biomes_left) return std::unexpected("too many structure biome choices");
            biomes_left -= entry.biomes.size();
        }
    }
    // Reject cycles and bound the worst-case probes, including transitive
    // exclusions. Do this before sampling biomes or touching any columns.
    std::size_t remaining = 65536;
    for (std::size_t i = 0; i < sets.size(); ++i) {
        std::size_t weight = 1, target = i;
        for (int depth = 0;; ++depth) {
            if (depth > 8 || weight > remaining) return std::unexpected("excessive structure exclusions");
            remaining -= weight;
            const auto& set = sets[target];
            if (set.exclude.empty()) break;
            const auto other = names.find(set.exclude);
            if (other == names.end()) return std::unexpected("unknown excluded structure set " + set.exclude);
            result->cache_[target].exclude = other->second;
            target = other->second;
            const auto width = 2u * set.exclusion_radius + 1u;
            const auto area = width * width;
            if (weight > remaining / area) return std::unexpected("excessive structure exclusions");
            weight *= area;
        }
    }
    for (std::size_t i = 0; i < sets.size(); ++i) {
        if (sets[i].pattern != Pattern::concentric) continue;
        auto& cache = result->cache_[i];
        cache.rings = concentric(sets[i], rings.seed.value_or(seed), source, rings.fixed_biome);
        cache.sorted = cache.rings;
        std::ranges::sort(cache.sorted);
    }
    result->sets_ = std::move(sets);
    return Handle(std::move(result));
}

std::span<const ChunkPos> StructureLayout::ring_positions(std::size_t set) const {
    return cache_.at(set).rings;
}

bool StructureLayout::matches(std::size_t index, ChunkPos pos) const {
    const auto& set = sets_[index];
    const auto& data = cache_[index];
    if (set.pattern == Pattern::concentric) {
        if (!std::ranges::binary_search(data.sorted, pos)) return false;
    } else if (set.candidate(seed_, pos) != pos) return false;
    if (!frequent(set, seed_, pos)) return false;
    if (data.exclude) {
        const int radius = set.exclusion_radius;
        for (int x = -radius; x <= radius; ++x)
            for (int z = -radius; z <= radius; ++z)
                if (matches(*data.exclude, {pos.x + x, pos.z + z})) return false;
    }
    return true;
}

bool StructureLayout::selected(std::size_t set, ChunkPos pos) const {
    return set < sets_.size() && sets_[set].active && in_world(pos) && matches(set, pos);
}

std::vector<std::size_t> StructureLayout::attempts(std::size_t index, ChunkPos pos) const {
    if (!selected(index, pos)) return {};
    const auto& choices = sets_[index].members;
    if (choices.size() == 1) return {0};
    std::vector<std::size_t> order;
    order.reserve(choices.size());
    std::array<bool, 256> used{};
    int total = 0;
    for (const auto& item : choices) total += static_cast<int>(item.weight);
    auto sequence = start_random(seed_, pos);
    while (total) {
        int draw = sequence.next_int(total);
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (used[i]) continue;
            const auto weight = static_cast<int>(choices[i].weight);
            if ((draw -= weight) < 0) {
                order.push_back(i);
                used[i] = true;
                total -= weight;
                break;
            }
        }
    }
    return order;
}
} // namespace circuit::gameplay
