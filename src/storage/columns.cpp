// SPDX-License-Identifier: AGPL-3.0-only
#include "columns.hpp"
#include "checkpoint_format.hpp"
#include <algorithm>
#include <circuit/protocol/codec.hpp>
#include <format>
#include <iterator>

namespace circuit::storage::detail {
namespace {
using contracts::ChunkKey;
using contracts::ChunkPos;
using gameplay::LevelDump;
constexpr std::string_view generation_magic = "CIRCGEN\x01";

std::optional<ChunkPos> owner(const gameplay::Entity& e) {
    if (!contracts::within_border(e.position)) return {};
    return chunk_of(contracts::block_of({e.position.x, 0, e.position.z}));
}
ChunkPos owner(const LevelDump::PendingTick& tick) { return chunk_of(tick.tick.pos); }
template <typename T>
ChunkPos owner(const std::pair<contracts::BlockPos, T>& entry) { return chunk_of(entry.first); }

// The same ownership rules apply in both directions. The block-event FIFO
// stays in the level header because it orders work across columns.
bool visit_lists(LevelDump& level, auto visit) {
    return visit(level.blocks, &LevelDump::blocks) && visit(level.block_entities, &LevelDump::block_entities) &&
           visit(level.entities, &LevelDump::entities) && visit(level.ticks, &LevelDump::ticks) &&
           visit(level.turn_offs, &LevelDump::turn_offs);
}

Status store_column(Filesystem& fs, const Path& root, const std::string& hash, const protocol::Bytes& bytes,
                    std::set<std::string>& damaged) {
    const auto name = column_name(hash);
    const auto path = root / name;
    if (fs.exists(path)) {
        // Also handles a retry after a crash before the manifest switch.
        auto existing = fs.read_file(path);
        if (!existing) return std::unexpected(existing.error());
        if (*existing == bytes) return {};
        // Replaying the fallback can produce the exact original bytes.
        // Keep the damaged copy for diagnosis before repairing its slot.
        const auto archive = root / ("damaged-" + name);
        if (!damaged.contains(name) || fs.exists(archive)) return std::unexpected("conflicting column " + name);
        if (auto ok = fs.rename(path, archive); !ok) return ok;
        damaged.erase(name);
    }
    const auto tmp = root / (name + ".tmp");
    if (auto ok = fs.write_file(tmp, bytes); !ok) return ok;
    return fs.rename(tmp, path);
}

// Remove column-local data from this snapshot, moving just the requested
// payloads to the encoder. Rebuild the index from current membership so a
// removed column cannot leak back into the next generation.
Status split(LevelDump& level, const ColumnIndex& previous, const std::set<ChunkKey>* dirty, ColumnIndex& next,
             std::map<ChunkPos, LevelDump>& changed) {
    for (const auto& chunk : level.chunks) {
        const ChunkKey key{level.dimension, chunk.pos};
        auto [slot, inserted] = next.try_emplace(key);
        if (!inserted) return std::unexpected("duplicate column");
        if (const auto old = previous.find(key); dirty && !dirty->contains(key) && old != previous.end()) {
            slot->second = old->second;
        } else {
            auto& column = changed[chunk.pos];
            column.dimension = level.dimension;
            column.chunks.push_back(chunk);
        }
    }
    level.chunks.clear();
    const bool ok = visit_lists(level, [&](auto& list, auto member) {
        for (auto& item : list) {
            const std::optional<ChunkPos> pos = owner(item);
            if (!pos) return false;
            if (const auto it = changed.find(*pos); it != changed.end()) (it->second.*member).push_back(std::move(item));
            else if (!next.contains({level.dimension, *pos})) return false;
        }
        list.clear();
        return true;
    });
    if (!ok) return std::unexpected("entry outside its column");
    return {};
}
} // namespace

std::string column_name(std::string_view sha) { return std::format("col-{}.bin", sha); }

std::expected<Generation, std::string> stage_columns(Filesystem& fs, const Path& root, std::uint64_t generation, Checkpoint c,
                                                    const ColumnIndex& previous, const std::set<ChunkKey>* dirty,
                                                    std::set<std::string>& damaged) {
    if (c.state.entity_namespace) {
        if (const auto ids = entity::restore_occupied_uuids(c.state); !ids) return std::unexpected(ids.error());
    }
    Generation result;
    const auto format = c.rules_id == contracts::player_rules ? player_format : c.state.entity_namespace ? identity_format : legacy_format;
    for (auto& level : c.state.levels) {
        std::map<ChunkPos, LevelDump> changed;
        if (auto ok = split(level, previous, dirty, result.columns, changed); !ok) return std::unexpected(ok.error());
        for (const auto& [pos, column] : changed) {
            const auto bytes = encode_column(column, format);
            if (const auto ok = decode_column(bytes, {level.dimension, pos}, format); !ok) return std::unexpected(ok.error());
            auto& hash = result.columns.at({level.dimension, pos});
            hash = sha256_hex(bytes);
            if (auto ok = store_column(fs, root, hash, bytes, damaged); !ok) return std::unexpected(ok.error());
        }
    }
    const auto header = encode_checkpoint(c);
    if (const auto ok = decode_header(header, {}); !ok) return std::unexpected(ok.error());
    protocol::Writer w;
    w.raw(protocol::as_bytes(generation_magic)).i64(static_cast<std::int64_t>(generation)).prefixed_bytes(header);
    w.varint(static_cast<std::int32_t>(result.columns.size()));
    for (const auto& [key, hash] : result.columns)
        w.u8(static_cast<std::uint8_t>(key.dimension)).i32(key.pos.x).i32(key.pos.z).string(hash, 64);
    result.bytes = w.take();
    return result;
}

std::expected<Checkpoint, std::string> load_columns(const Filesystem& fs, const Path& root, std::uint64_t generation,
                                                   std::span<const std::byte> bytes, std::int32_t format, ColumnIndex& columns,
                                                   bool& unsupported, std::set<std::string>& damaged) {
    protocol::Reader r(bytes);
    const auto magic = r.raw(generation_magic.size());
    const auto serial = r.i64();
    if (!magic || !std::ranges::equal(*magic, protocol::as_bytes(generation_magic))) {
        unsupported = true;
        return std::unexpected("unsupported generation format");
    }
    if (serial != static_cast<std::int64_t>(generation)) return std::unexpected("generation number mismatch");
    const auto size = r.length(CheckpointLimits{}.max_bytes);
    if (!size) return std::unexpected("invalid world header size");
    const auto header = r.raw(*size);
    if (!header || checkpoint_format(*header) != format) {
        unsupported = true;
        return std::unexpected("generation belongs to another checkpoint format");
    }
    auto result = decode_header(*header, {});
    if (!result) return std::unexpected(result.error());
    auto& state = result->state;
    for (auto& level : state.levels)
        if (!level.chunks.empty() || !visit_lists(level, [](const auto& list, auto) { return list.empty(); }))
            return std::unexpected("column payload inside world header");
    const auto count = r.length(std::size_t{1} << 28, 74); // dimension, position, prefixed hash
    if (!count) return std::unexpected("invalid column count");
    for (std::size_t i = 0; i < *count; ++i) {
        const auto dimension = r.u8();
        const auto x = r.i32(), z = r.i32();
        const auto hash = r.string(64);
        if (!dimension || !contracts::valid_dimension(*dimension) || !x || !z || !hash || hash->size() != 64 ||
            hash->find_first_not_of("0123456789abcdef") != std::string::npos)
            return std::unexpected("invalid column reference");
        const ChunkKey key{static_cast<contracts::DimensionId>(*dimension), {*x, *z}};
        if (!columns.empty() && key <= columns.rbegin()->first) return std::unexpected("duplicate or unsorted column");
        const auto level = std::ranges::find(state.levels, key.dimension, &LevelDump::dimension);
        if (level == state.levels.end()) return std::unexpected("column without a level");
        const auto file = column_name(*hash);
        auto data = fs.read_file(root / file);
        if (!data) return std::unexpected(data.error());
        if (sha256_hex(*data) != *hash) {
            damaged.insert(file);
            return std::unexpected("damaged " + file);
        }
        auto column = decode_column(*data, key, format);
        if (!column) {
            unsupported = true;
            return std::unexpected(file + ": " + column.error());
        }
        const auto ok = visit_lists(*column, [&](auto& list, auto member) {
            for (const auto& item : list)
                if (owner(item) != key.pos) return false;
            auto& target = (*level).*member;
            target.insert(target.end(), std::make_move_iterator(list.begin()), std::make_move_iterator(list.end()));
            return true;
        });
        if (!ok) return std::unexpected("misplaced data in " + file);
        level->chunks.push_back(column->chunks.front());
        columns.emplace(key, *hash);
    }
    if (r.remaining()) return std::unexpected("trailing generation data");
    gameplay::canonicalize(state);
    if (state.entity_namespace) {
        if (const auto ids = entity::restore_occupied_uuids(state); !ids) return std::unexpected(ids.error());
    }
    return result;
}

} // namespace circuit::storage::detail
