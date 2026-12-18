// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_columns.hpp"
#include <algorithm>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/flat.hpp>

namespace circuit::storage::detail {
namespace {
using contracts::DimensionId;
using gameplay::BlockState;
using gameplay::LevelDump;

// Cap amplification independently of the compressed header size. A writer
// beyond either bound keeps using ordinary files for the remaining columns.
constexpr std::size_t max_records = std::size_t{1} << 18;
constexpr std::size_t max_cells = std::size_t{1} << 25;

bool valid_record(const LevelDump::Chunk& c, contracts::Tick now) {
    constexpr auto bound = contracts::world_border / 16;
    if (c.pos.x < -bound || c.pos.x >= bound || c.pos.z < -bound || c.pos.z >= bound ||
        c.generation > INT32_MAX || gameplay::status_of(c.load) != c.level ||
        c.load > c.simulation || c.simulation > contracts::unloaded_level) return false;
    // The legacy lifecycle records the next tick on unload. A live
    // directory records the current tick, including a save at time zero.
    if (c.level == gameplay::ChunkLevel::unloaded)
        return !c.resumes && (c.saved_at <= now || c.saved_at - now == 1);
    return !c.saved_at && (!c.resumes || (c.resumes > now && c.resumes - now <= gameplay::reload_resume));
}

std::string resource(BlockState s) {
    using namespace gameplay;
    if (s == blocks::air()) return "minecraft:air";
    if (s == blocks::stone()) return "minecraft:stone";
    if (s == blocks::glass()) return "minecraft:glass";
    if (s == blocks::obsidian()) return "minecraft:obsidian";
    if (s.is(BlockType::other))
        if (const auto block = registry::block_of(s.registry_state()))
            return "minecraft:" + std::string(registry::game_name(*block));
    return {};
}

bool supported(const std::vector<BlockState>& rows, const contracts::VersionBundle& bundle) {
    if (rows.empty()) return true;
    if (rows.back().is_air()) return false;
    // Legacy single stone floors do not require two rows of spawn clearance.
    if (rows.back() == gameplay::blocks::stone() &&
        std::ranges::count(rows, gameplay::blocks::air()) == static_cast<std::ptrdiff_t>(rows.size() - 1)) return true;
    gameplay::FlatLayers layers;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i && rows[i - 1] == rows[i]) {
            ++layers.back().height;
        } else {
            auto name = resource(rows[i]);
            if (name.empty()) return false;
            layers.push_back({std::move(name), 1});
        }
    }
    // Check exact defaults in this release, including non-solid exclusions.
    // Never silently reinterpret a stored row after a registry change.
    const auto expanded = gameplay::expand_flat_layers(bundle, layers);
    return expanded && *expanded == rows;
}

std::size_t cell_count(const std::vector<BlockState>& rows) {
    return 256 * static_cast<std::size_t>(std::ranges::count_if(rows, [](BlockState s) { return !s.is_air(); }));
}
} // namespace

std::expected<FlatRows, std::string> FlatRows::resolve(const Checkpoint& c, const FlatColumns& flat) {
    if (flat.void_start_platform || flat.tree) return std::unexpected("flat feature storage is not active");
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle) return std::unexpected("unknown flat terrain bundle");
    std::optional<DimensionId> previous;
    for (const auto& level : c.state.levels) {
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(level.dimension)) ||
            (previous && *previous >= level.dimension)) return std::unexpected("invalid or unsorted flat dimension");
        previous = level.dimension;
    }
    const auto& shape = (*bundle)->world;
    FlatRows result;
    result.min_y_ = shape.min_y;
    result.now_ = c.state.time;
    if (flat.floor_y) {
        if (!flat.layers.empty() || !shape.contains_y(*flat.floor_y)) return std::unexpected("invalid flat stone floor");
        result.rows_.resize(static_cast<std::size_t>(*flat.floor_y - shape.min_y), gameplay::blocks::air());
        result.rows_.push_back(gameplay::blocks::stone());
    } else if (!flat.layers.empty()) {
        auto rows = gameplay::expand_flat_layers(**bundle, flat.layers);
        if (!rows) return std::unexpected(rows.error());
        result.rows_ = std::move(*rows);
    }
    if (result.rows_.size() > UINT16_MAX || !supported(result.rows_, **bundle))
        return std::unexpected("unsupported flat terrain profile");
    result.cells_ = cell_count(result.rows_);
    return result;
}

std::expected<FlatRows, std::string> FlatRows::read(protocol::Reader& r, const Checkpoint& c) {
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    const auto size = r.u16();
    if (!bundle || !size || *size > (*bundle)->world.height) return std::unexpected("invalid flat terrain height");
    FlatRows result;
    result.min_y_ = (*bundle)->world.min_y;
    result.now_ = c.state.time;
    result.rows_.reserve(*size);
    for (std::size_t i = 0; i < *size; ++i) {
        const auto raw = r.i32();
        if (!raw) return std::unexpected("missing flat terrain row");
        const auto state = BlockState::decode(static_cast<std::uint32_t>(*raw));
        if (!state || state->is_unloaded()) return std::unexpected("invalid flat terrain row");
        result.rows_.push_back(*state);
    }
    if (!supported(result.rows_, **bundle)) return std::unexpected("unsupported flat terrain rows");
    result.cells_ = cell_count(result.rows_);
    return result;
}

void FlatRows::write(protocol::Writer& w) const {
    w.u16(static_cast<std::uint16_t>(rows_.size()));
    for (const auto row : rows_) w.i32(static_cast<std::int32_t>(row.raw()));
}

bool FlatRows::fits(std::size_t count) const {
    return count <= max_records && (!cells_ || count <= max_cells / cells_);
}

bool FlatRows::ordered(const LevelDump& level) const {
    std::optional<contracts::ChunkPos> previous;
    for (const auto& chunk : level.chunks) {
        if (!valid_record(chunk, now_) || (previous && *previous >= chunk.pos)) return false;
        previous = chunk.pos;
    }
    const auto& cells = level.blocks;
    return std::adjacent_find(cells.begin(), cells.end(),
                              [](const auto& a, const auto& b) { return a.first >= b.first; }) == cells.end();
}

bool FlatRows::matches(const LevelDump& column, std::size_t count) const {
    if (column.dimension != DimensionId::overworld || column.chunks.size() != 1 || !valid_record(column.chunks.front(), now_) ||
        !fits(count) || column.blocks.size() != cells_ || !column.block_entities.empty() || !column.entities.empty() ||
        !column.ticks.empty() || !column.turn_offs.empty()) return false;
    // A complete count of distinct, correctly owned cells proves that there
    // are no holes. Interior air is implicit and cannot have a stored cell.
    const auto chunk = column.chunks.front().pos;
    std::optional<contracts::BlockPos> previous;
    for (const auto& [pos, raw] : column.blocks) {
        if (!raw || contracts::chunk_of(pos) != chunk || (previous && *previous >= pos)) return false;
        const auto y = static_cast<std::int64_t>(pos.y) - min_y_;
        if (y < 0 || static_cast<std::size_t>(y) >= rows_.size() || rows_[static_cast<std::size_t>(y)].raw() != raw)
            return false;
        previous = pos;
    }
    return true;
}

Status FlatRows::restore(LevelDump& level, const std::vector<LevelDump::Chunk>& records, ColumnIndex& owners) const {
    if (level.dimension != DimensionId::overworld || records.empty() || !fits(records.size()))
        return std::unexpected("invalid flat column count");
    std::optional<contracts::ChunkPos> previous;
    for (const auto& record : records) {
        if (!valid_record(record, now_) || (previous && *previous >= record.pos))
            return std::unexpected("invalid or unsorted flat column");
        // Reserve ownership for checking waiting entities. No external
        // reference is borrowed or retained for an inline record.
        if (!owners.try_emplace(contracts::ChunkKey{level.dimension, record.pos}).second)
            return std::unexpected("duplicate flat column");
        previous = record.pos;
    }
    const auto extra = records.size() * cells_;
    if (extra > level.blocks.max_size() - level.blocks.size()) return std::unexpected("too many flat terrain cells");
    level.chunks.insert(level.chunks.end(), records.begin(), records.end());
    if (!extra) return {};
    // Skip interior air once, even when a single floor is near max Y.
    std::vector<std::pair<std::int32_t, std::uint32_t>> solid;
    for (std::size_t i = 0; i < rows_.size(); ++i)
        if (!rows_[i].is_air()) solid.emplace_back(min_y_ + static_cast<std::int32_t>(i), rows_[i].raw());
    level.blocks.reserve(level.blocks.size() + extra);
    for (const auto& record : records) {
        const auto origin = contracts::chunk_origin(record.pos);
        for (std::int32_t x = 0; x < 16; ++x)
            for (const auto& [y, raw] : solid)
                for (std::int32_t z = 0; z < 16; ++z)
                    level.blocks.emplace_back(contracts::BlockPos{origin.x + x, y, origin.z + z}, raw);
    }
    return {};
}

} // namespace circuit::storage::detail
