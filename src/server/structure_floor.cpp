// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_floor.hpp"
#include "settlement_catalog.hpp"
#include "structure_json.hpp"
#include <mutex>

namespace circuit::server {
namespace {
struct Slot {
    std::optional<contracts::BlockPos> pos;
    std::optional<int> height;
    StructureProbe query{};
};
struct Floors {
    std::optional<contracts::ChunkPos> pos;
    std::array<int, 256> values{};
};
struct Supports {
    std::optional<contracts::ChunkPos> column;
    // One byte per cell. Keep at most sixteen columns irrespective of
    // the number of origins surveyed. A corner may search multiple
    // disjoint ledges without evaluating a density graph at every Y.
    std::vector<std::uint8_t> flags;
};
struct FloorCache {
    std::mutex guard;
    std::array<Slot, 2048> entries{};
    std::array<Floors, 256> survey{};
    std::array<Supports, 16> supports{};
};

std::optional<int> scan(const SpatialDensity& field, const std::optional<Aquifer>& aquifer,
                        contracts::WorldShape shape, int sea, contracts::BlockPos from) {
    // Use the very same interpolated column as terrain generation. A point
    // query would evaluate the graph outside its interpolation cells.
    const auto pos = contracts::chunk_of(from);
    const auto samples = field.column(pos);
    const auto local = aquifer ? aquifer->fill(pos, samples) : Aquifer::Cells{};
    const int index = (from.x & 15) + 16 * (from.z & 15);
    const auto cell = [&](int y) {
        const auto i = (y - shape.min_y) * 256 + index;
        if (!local.empty()) return local.at(i);
        return samples.at(i) > 0. ? AquiferCell::solid : AquiferCell::air;
    };
    for (int y = from.y; y - 1 > sea && y > shape.min_y; --y) {
        if (cell(y) == AquiferCell::air && cell(y - 1) == AquiferCell::solid)
            return y - 1;
    }
    return {};
}
} // namespace

bool needs_structure_stages(const data::DataPacks& packs) {
    const auto* files = packs.resources("worldgen/structure");
    if (!files) return false;
    std::size_t budget = 16u << 20;
    for (const auto& [key, bytes] : *files) {
        auto value = structure_json::load(files, key, budget);
        const auto type = structure_json::id(structure_json::text(structure_json::field(value, "type")));
        // The program for undecorated terrain only knows rigid jigsaws on
        // the surface. Everything else needs the density stages.
        if (type != "minecraft:jigsaw") return true;
        const auto step = structure_json::text(structure_json::field(value, "step"));
        if (step != "surface_structures") return true;
        const auto* adaptation = value.find("terrain_adaptation");
        const auto relief = adaptation ? structure_json::text(*adaptation) : std::string("none");
        try {
            if (jigsaw::settlement_profile({type, step, relief, {}, std::move(value)}, packs)) return true;
        } catch (const std::invalid_argument&) {
            // The program reports a broken pool if a set selects it.
        }
    }
    return false;
}

StructureFloor structure_floor(SpatialDensity field, contracts::WorldShape shape, int sea,
                               std::optional<Aquifer> aquifer) {
    return [field = std::move(field), shape, sea, aquifer = std::move(aquifer),
            cache = std::make_shared<FloorCache>()](contracts::BlockPos pos, StructureProbe query) -> std::optional<int> {
        if (query == StructureProbe::covered_below || query == StructureProbe::solid_below) {
            if (pos.y < shape.min_y) return {};
            const auto chunk = contracts::chunk_of(pos);
            auto& slot = cache->supports[(chunk.x & 3) + 4 * (chunk.z & 3)];
            const auto cell = (pos.x & 15) + 16 * (pos.z & 15);
            const auto visit = [&](const Supports& values) -> std::optional<int> {
                const auto bit = query == StructureProbe::covered_below ? 2 : 1;
                const auto from = std::min<int>(pos.y - shape.min_y, shape.height - 1);
                for (int i = from; i >= 0; --i)
                    if (values.flags.at(i * 256 + cell) & bit) return shape.min_y + i;
                return {};
            };
            {
                const std::lock_guard guard(cache->guard);
                if (slot.column == chunk) return visit(slot);
            }
            const auto samples = field.column(chunk);
            const auto local = aquifer ? aquifer->fill(chunk, samples) : Aquifer::Cells{};
            Supports result{chunk, {}};
            result.flags.resize(static_cast<std::size_t>(shape.height) * 256);
            for (std::size_t i = 0; i < result.flags.size(); ++i) {
                if (!local.empty()) {
                    const auto state = local.at(i);
                    result.flags[i] = state == AquiferCell::solid ? 3 : state == AquiferCell::air ? 0 : 2;
                } else {
                    const int y = shape.min_y + static_cast<int>(i / 256);
                    result.flags[i] = samples.at(i) > 0. ? 3 : y < sea ? 2 : 0;
                }
            }
            const auto value = visit(result);
            const std::lock_guard guard(cache->guard);
            slot = std::move(result);
            return value;
        }
        if (query == StructureProbe::ocean_floor) {
            // Ships can inspect every point of an entire footprint. Keep
            // one compact height row per source column, never one density
            // graph evaluation per block. Do not hold the lock while sampling.
            const auto column = contracts::chunk_of(pos);
            const auto hash = static_cast<unsigned>(column.x) * 133u ^ static_cast<unsigned>(column.z) * 17u;
            auto& entry = cache->survey[hash % cache->survey.size()];
            const auto index = (pos.z & 15) * 16 + (pos.x & 15);
            {
                const std::lock_guard guard(cache->guard);
                if (entry.pos == column) return entry.values[index];
            }
            const auto samples = field.column(column);
            const auto local = aquifer ? aquifer->fill(column, samples) : Aquifer::Cells{};
            Floors result{column};
            for (int cell = 0; cell < 256; ++cell) {
                int y = shape.height;
                while (y > 0) {
                    const auto i = (y - 1) * 256 + cell;
                    if (local.empty() ? samples.at(i) > 0. : local.at(i) == AquiferCell::solid) break;
                    --y;
                }
                // Biome eligibility uses the last occupied block.
                result.values[cell] = shape.min_y + y - 1;
            }
            const std::lock_guard guard(cache->guard);
            entry = result;
            return result.values[index];
        } else {
            if (!shape.contains_y(pos.y)) throw std::invalid_argument("invalid fossil scan height");
            if (pos.y - 1 <= sea) return {};
        }
        const auto key = static_cast<unsigned>(pos.x) * 196613u ^ static_cast<unsigned>(pos.z) * 1009u ^
                         static_cast<unsigned>(pos.y) * 67u;
        auto& entry = cache->entries[key % cache->entries.size()];
        {
            const std::lock_guard guard(cache->guard);
            if (entry.pos == pos && entry.query == query) return entry.height;
        }
        const auto height = scan(field, aquifer, shape, sea, pos);
        const std::lock_guard guard(cache->guard);
        entry = {pos, height, query};
        return height;
    };
}
} // namespace circuit::server
