// SPDX-License-Identifier: AGPL-3.0-only
#include "columns.hpp"
#include "column_writes.hpp"
#include "checkpoint_format.hpp"
#include "flat_columns.hpp"
#include <algorithm>
#include <chrono>
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/codec.hpp>
#include <cmath>
#include <format>
#include <iterator>
#include <type_traits>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/stat.h>
#endif

namespace circuit::storage::detail {
namespace {
using contracts::ChunkKey;
using contracts::ChunkPos;
using gameplay::LevelDump;
constexpr std::string_view generation_magic = "CIRCGEN";
constexpr std::uint8_t original = 1, with_awaiting = 2, with_leaves = 8, with_settled_leaves = 10;
constexpr std::uint8_t with_spatial_leaves = 11, with_empty_dimensions = 12;
constexpr std::uint8_t with_spatial_fluids = 13;
bool spatial_overlay(std::uint8_t version) {
    return version == with_spatial_leaves || version == with_spatial_fluids;
}
bool leaf_generation(std::uint8_t version) {
    return version == with_leaves || version == with_settled_leaves || spatial_overlay(version);
}
bool shared_generation(std::uint8_t version) {
    if (leaf_generation(version)) return true;
    switch (static_cast<FlatRows::Kind>(version)) {
    case FlatRows::Kind::rows:
    case FlatRows::Kind::platform:
    case FlatRows::Kind::tree:
    case FlatRows::Kind::grove:
    case FlatRows::Kind::spatial:
    case FlatRows::Kind::biomes: return true;
    }
    return false;
}

bool base_generation(std::uint8_t version) {
    return version == original || version == with_awaiting || shared_generation(version);
}

std::optional<ChunkPos> owner(const gameplay::Entity& e) {
    if (!contracts::within_border(e.position)) return {};
    return chunk_of(contracts::block_of({e.position.x, 0, e.position.z}));
}
ChunkPos owner(const LevelDump::PendingTick& tick) { return chunk_of(tick.tick.pos); }
template <typename T>
ChunkPos owner(const std::pair<contracts::BlockPos, T>& entry) { return chunk_of(entry.first); }

// A newly spawned entity can land just over a column edge before the
// destination exists. It stays in the header until first load. A saved,
// unloaded column already owns its entities and must never use this path.
bool awaiting_first_load(const Checkpoint& c, contracts::DimensionId dimension, const gameplay::Entity& e,
                         const ColumnIndex& columns) {
    const auto pos = owner(e);
    if (gameplay::animal_species(e.kind) || e.command_summoned_item() || e.has_item_portal_state() || e.item_owner()) return false;
    if (!pos || columns.contains({dimension, *pos}) || e.tick_count || e.returns) return false;
    const auto cell = contracts::block_of({e.position.x, 0, e.position.z});
    if (!std::ranges::any_of(contracts::horizontal_directions, [&](auto direction) {
            const auto neighbor = cell.relative(direction);
            return contracts::within_border(neighbor) && columns.contains({dimension, chunk_of(neighbor)});
        })) return false;

    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle) return false;
    const auto& shape = (*bundle)->shape(dimension);
    const auto floor = static_cast<double>(shape.min_y) - 131072;
    const auto ceiling = static_cast<double>(shape.min_y) + shape.height + 4096;
    const auto kind = static_cast<std::uint8_t>(e.kind);
    return kind && kind < gameplay::entity_kind_count && e.position.y >= floor && e.position.y < ceiling &&
           gameplay::valid_velocity(e.velocity) && e.piston_tick <= c.state.time && contracts::finite(e.piston_push) &&
           std::max({std::abs(e.piston_push.x), std::abs(e.piston_push.y), std::abs(e.piston_push.z)}) <= 0.51 &&
           e.fall_distance >= 0 && e.fall_distance <= ceiling - floor && !gameplay::entity_payload_fault(e);
}

// Validate the whole snapshot, including collisions between header and column
// entities. Identity-aware formats also check UUID occupancy against players.
Status check_ids(const gameplay::WorldDump& state) {
    if (state.entity_namespace) {
        if (const auto ids = entity::restore_occupied_uuids(state); !ids) return std::unexpected(ids.error());
    } else {
        std::set<contracts::EntityId> ids;
        for (const auto& level : state.levels)
            for (const auto& e : level.entities)
                if (!e.id.value || e.id.value >= state.next_entity_id || !ids.insert(e.id).second || e.uuid != entity::Uuid{})
                    return std::unexpected("invalid or duplicate entity id");
    }
    return {};
}

// The same ownership rules apply in both directions. The block-event FIFO
// stays in the level header because it orders work across columns.
bool visit_lists(auto& level, auto visit) {
    return visit(level.blocks, &LevelDump::blocks) && visit(level.block_entities, &LevelDump::block_entities) &&
           visit(level.entities, &LevelDump::entities) && visit(level.ticks, &LevelDump::ticks) &&
           visit(level.turn_offs, &LevelDump::turn_offs);
}

Status store_column(Filesystem& fs, ColumnWrites& writes, const Path& root, const std::string& hash,
                    const protocol::Bytes& bytes, std::set<std::string>* damaged) {
    const auto name = column_name(hash);
    const auto path = root / name;
    if (fs.exists(path)) {
        // Also handles a retry after a crash before the manifest switch.
        // Leave a descriptor available even under a low open-file limit.
        if (auto ok = writes.flush(); !ok) return ok;
        auto existing = fs.read_file(path);
        if (!existing) return std::unexpected(existing.error());
        if (*existing == bytes) return {};
        // Replaying the fallback can produce the exact original bytes.
        // Keep the damaged copy for diagnosis before repairing its slot.
        const auto archive = root / ("damaged-" + name);
        if (!damaged || !damaged->contains(name) || fs.exists(archive)) return std::unexpected("conflicting column " + name);
        if (auto ok = fs.rename(path, archive); !ok) return ok;
        damaged->erase(name);
    }
    return writes.stage(path, bytes);
}

// Remove column-local data from this snapshot, moving just the requested
// payloads to the encoder. Rebuild the index from current membership so a
// removed column cannot leak back into the next generation.
Status split(const Checkpoint& c, LevelDump& level, const ColumnIndex& previous, const std::set<ChunkKey>* dirty, ColumnIndex& next,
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
    std::vector<gameplay::Entity> awaiting;
    const bool ok = visit_lists(level, [&](auto& list, auto member) {
        for (auto& item : list) {
            const std::optional<ChunkPos> pos = owner(item);
            if (!pos) return false;
            if (const auto it = changed.find(*pos); it != changed.end()) (it->second.*member).push_back(std::move(item));
            else if (!next.contains({level.dimension, *pos})) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(item)>, gameplay::Entity>) {
                    if (!awaiting_first_load(c, level.dimension, item, next)) return false;
                    awaiting.push_back(std::move(item));
                } else return false;
            }
        }
        list.clear();
        return true;
    });
    if (!ok) return std::unexpected("entry outside its column");
    level.entities = std::move(awaiting);
    return {};
}

// Leave room for a full ColumnWrites group plus log and connection activity.
// The foreground save keeps the original low-descriptor fallback.
bool preparation_headroom() {
#ifdef __linux__
    constexpr rlim_t reserve = 32 + 16;
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur < reserve) return false;
    struct stat info{};
    if (::stat("/proc/self/fd", &info) != 0) return false;
    if (info.st_size > 0) return static_cast<rlim_t>(info.st_size) <= limit.rlim_cur - reserve;
    // Older kernels do not report the descriptor count in st_size.
    std::error_code error;
    std::filesystem::directory_iterator it("/proc/self/fd", error);
    auto available = limit.rlim_cur;
    for (; !error && it != std::filesystem::directory_iterator{}; it.increment(error))
        if (available-- <= reserve) return false;
    return !error;
#else
    return true;
#endif
}

struct Payloads {
    ColumnIndex columns;
    CheckpointFormat format;
    std::uint8_t version{original};
    std::size_t empty_columns{};
    std::size_t inline_count{};
    std::optional<FlatRows> rows;
    std::vector<std::string> digests;
    LeafOverlay leaves;
};

std::expected<Payloads, std::string> write_payloads(Filesystem& fs, const Path& root, Checkpoint& c,
                                                   const ColumnIndex& previous, const std::set<ChunkKey>* dirty,
                                                   std::set<std::string>* damaged, const std::optional<FlatColumns>& flat) {
    if (auto ok = check_ids(c.state); !ok) return std::unexpected(ok.error());
    Payloads result;
    ColumnWrites writes(fs);
    const bool background = !damaged && dynamic_cast<PosixFilesystem*>(&fs);
    std::size_t count{};
    auto next_check = std::chrono::steady_clock::time_point::min();
    // Older readers must see the enhanced format in the generation header
    // even when every extended entity is in a clean, reused column.
    const auto format = saving_format(c);
    if (!format) return std::unexpected(format.error());
    result.format = *format;
    // Leaf overlays and empty secondary columns require the v15 layout.
    const bool current = format->base == player_format && c.rules_id == contracts::portal_rules &&
                         c.state.entity_namespace;
    if (flat) {
        auto profile = FlatRows::resolve(c, *flat);
        if (!profile) return std::unexpected(profile.error());
        result.rows.emplace(std::move(*profile));
    }
    for (auto& level : c.state.levels) {
        if (result.rows && level.dimension == contracts::DimensionId::overworld && !result.rows->ordered(level))
            return std::unexpected("invalid or unsorted flat snapshot");
        std::map<ChunkPos, LevelDump> changed;
        if (auto ok = split(c, level, previous, dirty, result.columns, changed); !ok) return std::unexpected(ok.error());
        if (!level.entities.empty() && result.version == original) result.version = with_awaiting;
        for (const auto& [pos, column] : changed) {
            if (background && count++ % 32 == 0) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= next_check) {
                    if (!preparation_headroom())
                        return std::unexpected("insufficient file descriptor headroom for column preparation");
                    next_check = now + std::chrono::seconds(1);
                }
            }
            // Empty Nether and End records are literal snapshots. Never
            // reconstruct a secondary dimension with the overworld profile.
            if (result.rows && current && level.dimension != contracts::DimensionId::overworld &&
                result.inline_count < FlatRows::max_records && column.chunks.size() == 1 &&
                FlatRows::valid_empty(column.chunks.front(), c.state.time) &&
                visit_lists(column, [](const auto& entries, auto) { return entries.empty(); })) {
                level.chunks.push_back(column.chunks.front());
                result.columns.erase({level.dimension, pos});
                ++result.empty_columns;
                ++result.inline_count;
                continue;
            }
            std::string digest;
            if (result.rows && result.inline_count < FlatRows::max_records &&
                result.rows->matches(column, level.chunks.size() + 1, &digest,
                                     current ? &result.leaves : nullptr)) {
                if (!digest.empty()) result.digests.push_back(std::move(digest));
                // split() already checked ownership against the entire set.
                // Keep the lifecycle record in the header and no file hash.
                result.version = static_cast<std::uint8_t>(result.rows->kind());
                ++result.inline_count;
                level.chunks.push_back(column.chunks.front());
                result.columns.erase({level.dimension, pos});
                continue;
            }
            const auto bytes = encode_column(column, format->base);
            if (const auto ok = decode_column(bytes, {level.dimension, pos}, format->base); !ok) return std::unexpected(ok.error());
            auto& hash = result.columns.at({level.dimension, pos});
            hash = sha256_hex(bytes);
            if (auto ok = store_column(fs, writes, root, hash, bytes, damaged); !ok) return std::unexpected(ok.error());
        }
    }
    if (auto ok = writes.flush(); !ok) return std::unexpected(ok.error());
    if (result.leaves.settled || !result.leaves.ticks.empty()) {
        if (!result.digests.empty())
            result.version = result.leaves.has_fluids() ? with_spatial_fluids : with_spatial_leaves;
        else result.version = result.leaves.settled ? with_settled_leaves : with_leaves;
        auto& level = c.state.level(contracts::DimensionId::overworld);
        level.blocks.swap(result.leaves.blocks);
        level.ticks.swap(result.leaves.ticks);
        std::ranges::sort(result.leaves.missing);
    }
    return result;
}
} // namespace

std::string column_name(std::string_view sha) { return std::format("col-{}.bin", sha); }

Status prepare_column_files(Filesystem& fs, const Path& root, Checkpoint c, ColumnIndex previous,
                            std::optional<std::set<ChunkKey>> dirty, const std::optional<FlatColumns>& flat) {
    if (auto files = write_payloads(fs, root, c, previous, dirty ? &*dirty : nullptr, nullptr, flat); !files)
        return std::unexpected(files.error());
    return {};
}

std::expected<Generation, std::string> stage_columns(Filesystem& fs, const Path& root, std::uint64_t generation, Checkpoint c,
                                                    const ColumnIndex& previous, const std::set<ChunkKey>* dirty,
                                                    std::set<std::string>& damaged, const std::optional<FlatColumns>& flat) {
    auto files = write_payloads(fs, root, c, previous, dirty, &damaged, flat);
    if (!files) return std::unexpected(files.error());
    const auto header = encode_header(c, files->format);
    if (const auto ok = decode_header(header, {}); !ok) return std::unexpected(ok.error());
    protocol::Writer w;
    const auto version = files->empty_columns ? with_empty_dimensions : files->version;
    w.raw(protocol::as_bytes(generation_magic)).u8(version).i64(static_cast<std::int64_t>(generation)).prefixed_bytes(header);
    if (files->empty_columns)
        w.u8(files->version).varint(static_cast<std::int32_t>(files->empty_columns));
    if (leaf_generation(files->version)) {
        w.u8(static_cast<std::uint8_t>(files->rows->kind()));
        if (spatial_overlay(files->version)) w.u8(files->leaves.settled ? 1 : 0);
        w.varint(static_cast<std::int32_t>(files->leaves.missing.size()));
        for (const auto& pos : files->leaves.missing) w.i32(pos.x).i32(pos.y).i32(pos.z);
    }
    if (shared_generation(files->version)) files->rows->write(w, files->digests);
    w.varint(static_cast<std::int32_t>(files->columns.size()));
    for (const auto& [key, hash] : files->columns)
        w.u8(static_cast<std::uint8_t>(key.dimension)).i32(key.pos.x).i32(key.pos.z).string(hash, 64);
    return Generation{std::move(files->columns), w.take()};
}

std::expected<Checkpoint, std::string> load_columns(const Filesystem& fs, const Path& root, std::uint64_t generation,
                                                   std::span<const std::byte> bytes, std::int32_t format, ColumnIndex& columns,
                                                   bool& unsupported, std::set<std::string>& damaged,
                                                   const TerrainLoader& terrain) {
    protocol::Reader r(bytes);
    const auto magic = r.raw(generation_magic.size());
    auto version = r.u8();
    const auto serial = r.i64();
    if (!magic || !std::ranges::equal(*magic, protocol::as_bytes(generation_magic)) ||
        !version || (version != with_empty_dimensions && !base_generation(*version))) {
        unsupported = true;
        return std::unexpected("unsupported generation format");
    }
    // Do not replace a sealed compact generation with a fallback whose
    // data cannot represent the unsupported contents.
    const bool empty_dimensions = version == with_empty_dimensions;
    unsupported = empty_dimensions || shared_generation(*version);
    if (serial != static_cast<std::int64_t>(generation)) return std::unexpected("generation number mismatch");
    const auto size = r.length(CheckpointLimits{}.max_bytes);
    if (!size) return std::unexpected("invalid world header size");
    const auto header = r.raw(*size);
    std::size_t empty_count{};
    if (empty_dimensions) {
        version = r.u8();
        // These records precede the count in the sealed header. There
        // may be no external columns or profile bytes after it.
        const auto count = r.length(FlatRows::max_records, 0);
        if (!version || !base_generation(*version) || !count || !*count)
            return std::unexpected("invalid empty dimension profile");
        empty_count = *count;
    }
    const bool shared = shared_generation(*version);
    const auto layout = header ? checkpoint_format(*header) : CheckpointFormat{};
    if (!layout.valid() || layout.base != format) {
        unsupported = true;
        return std::unexpected("generation belongs to another checkpoint format");
    }
    auto result = decode_header(*header, {}, false, &unsupported);
    if (!result) return std::unexpected(result.error());
    unsupported = empty_dimensions || shared || layout.item_portals || layout.cow_activity || layout.item_no_gravity || layout.tick_targets ||
                  layout.scoreboard || layout.bossbars || layout.mobile_cows || layout.boss_order || layout.command_storage ||
                  layout.sheep_activity || layout.chicken_activity || layout.nether_items || layout.animal_injuries || layout.column_biomes || layout.inhabited_time || layout.player_credit || layout.creature_fire || layout.restored_hurt || layout.animal_attacker || layout.animal_profile || layout.animal_traits || layout.animal_names || layout.endermite_traits || layout.creature_air || layout.fluid_targets ||
                  layout.walking_injuries || layout.avatar_travel || layout.walking_flock || layout.pigs || layout.food_follow || layout.player_spawn || layout.sheared || layout.grazing || layout.player_sleep || layout.landing || layout.wild || layout.spawners || layout.adventure || layout.default_mode || layout.player_arrows || layout.arrow_injuries || layout.arrow_fire || layout.arrow_ammo || layout.fixed_wounds || layout.animal_effects || layout.item_owners || layout.animal_fractions || layout.wool_colors || layout.snowballs || layout.snow_contact || layout.eggs || layout.chicken_data || layout.animal_levels || layout.bottles || layout.pearls || layout.saved_pearls || layout.endermites || layout.farm_variants || layout.splashes || layout.splash_effects;
    auto& state = result->state;
    std::optional<FlatRows> rows;
    std::vector<LevelDump::Chunk> compact;
    std::optional<LeafOverlay> canopy;
    if (shared) {
        auto kind = static_cast<FlatRows::Kind>(*version);
        if (leaf_generation(*version)) {
            const auto inner = r.u8();
            bool settled = *version == with_settled_leaves;
            const bool spatial = spatial_overlay(*version);
            const bool fluids = *version == with_spatial_fluids;
            if (spatial) {
                const auto flag = r.u8();
                if (!flag || *flag > 1) return std::unexpected("invalid spatial leaf flag");
                settled = *flag != 0;
            }
            if (!inner || (!settled && !fluids && !layout.tick_targets) || layout.base != player_format ||
                result->rules_id != contracts::portal_rules || !state.entity_namespace)
                return std::unexpected("missing leaf profile or incompatible checkpoint");
            kind = static_cast<FlatRows::Kind>(*inner);
            if (spatial) {
                if (kind != FlatRows::Kind::spatial && kind != FlatRows::Kind::biomes)
                    return std::unexpected("invalid spatial profile in leaf generation");
            } else if (kind != FlatRows::Kind::tree && kind != FlatRows::Kind::grove)
                return std::unexpected("invalid tree profile in leaf generation");
            auto& level = state.level(contracts::DimensionId::overworld);
            canopy.emplace();
            canopy->settled = settled;
            canopy->blocks.swap(level.blocks);
            canopy->ticks.swap(level.ticks);
            if (canopy->has_fluids() != fluids)
                return std::unexpected("fluid tick queue disagrees with generation");
            const auto gaps = r.length(LeafOverlay::limit, 12);
            if (!gaps) return std::unexpected("invalid leaf removal count");
            canopy->missing.reserve(*gaps);
            for (std::size_t i = 0; i < *gaps; ++i) {
                const auto x = r.i32(), y = r.i32(), z = r.i32();
                if (!x || !y || !z) return std::unexpected("truncated leaf removal");
                const contracts::BlockPos pos{*x, *y, *z};
                if (i && pos <= canopy->missing.back()) return std::unexpected("unsorted leaf removals");
                canopy->missing.push_back(pos);
            }
        }
        auto profile = FlatRows::read(r, *result, kind, terrain);
        if (!profile) return std::unexpected(profile.error());
        rows.emplace(std::move(*profile));
        compact.swap(state.level(contracts::DimensionId::overworld).chunks);
    }
    std::map<contracts::DimensionId, std::vector<LevelDump::Chunk>> empty;
    if (empty_dimensions) {
        if (layout.base != player_format || result->rules_id != contracts::portal_rules ||
            !state.entity_namespace || compact.size() > FlatRows::max_records - empty_count)
            return std::unexpected("incompatible empty dimension profile");
        for (auto& level : state.levels) {
            if (level.dimension == contracts::DimensionId::overworld || level.chunks.empty()) continue;
            if (level.chunks.size() > empty_count) return std::unexpected("too many empty columns");
            std::optional<ChunkPos> previous;
            for (const auto& chunk : level.chunks) {
                if (!FlatRows::valid_empty(chunk, state.time) || (previous && chunk.pos <= *previous))
                    return std::unexpected("invalid empty column record");
                previous = chunk.pos;
            }
            empty_count -= level.chunks.size();
            empty[level.dimension].swap(level.chunks);
        }
        if (empty_count) return std::unexpected("missing empty column");
    }
    std::map<contracts::DimensionId, std::vector<gameplay::Entity>> awaiting;
    for (auto& level : state.levels) {
        if (version != original && !level.entities.empty()) awaiting[level.dimension].swap(level.entities);
        if (!level.chunks.empty() || !visit_lists(level, [](const auto& list, auto) { return list.empty(); }))
            return std::unexpected("column payload inside world header");
    }
    if (version == with_awaiting && awaiting.empty()) return std::unexpected("missing awaiting entities");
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
        if (!data) {
            unsupported = false;
            return std::unexpected(data.error());
        }
        if (sha256_hex(*data) != *hash) {
            unsupported = false;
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
    if (rows)
        if (auto ok = rows->restore(state.level(contracts::DimensionId::overworld), compact, columns,
                                    canopy ? &*canopy : nullptr); !ok)
            return std::unexpected(ok.error());
    // Wait until the external index has passed its ordering checks.
    // Every saved coordinate must have exactly one owner, including
    // while checking an entity awaiting its first load across a seam.
    for (const auto& [dimension, records] : empty) {
        auto& chunks = state.level(dimension).chunks;
        for (const auto& chunk : records) {
            if (!columns.try_emplace(ChunkKey{dimension, chunk.pos}).second)
                return std::unexpected("duplicate empty column");
            chunks.push_back(chunk);
        }
    }
    for (auto& [dimension, pending] : awaiting) {
        auto& target = state.level(dimension).entities;
        for (auto& e : pending) {
            if (!awaiting_first_load(*result, dimension, e, columns)) return std::unexpected("invalid awaiting entity");
            target.push_back(std::move(e));
        }
    }
    if (auto ok = check_ids(state); !ok) return std::unexpected(ok.error());
    if (auto ok = complete_snapshot(*result, layout, &unsupported); !ok) return std::unexpected(ok.error());
    if (rows || empty_dimensions) std::erase_if(columns, [](const auto& entry) { return entry.second.empty(); });
    unsupported = false;
    return result;
}

} // namespace circuit::storage::detail
