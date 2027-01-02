// SPDX-License-Identifier: AGPL-3.0-only
#include "columns.hpp"
#include "column_writes.hpp"
#include "checkpoint_format.hpp"
#include "flat_columns.hpp"
#include "structure_rows.hpp"
#include <algorithm>
#include <bit>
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
constexpr std::uint8_t with_spatial_fluids = 13, with_residents = 14;
constexpr std::uint8_t with_dimension_terrain = 15, with_dimension_state = 16;
constexpr std::uint8_t with_spatial_flow = 17, with_initial_objects = 18, with_structures = 19;
constexpr std::uint8_t with_structure_objects = 20;
bool inline_dimensions(std::uint8_t version) {
    return version == with_empty_dimensions || version == with_dimension_terrain || version == with_dimension_state;
}
// Bound the extra header work. Later occupied columns still have the
// original full-file representation when a generation reaches this limit.
constexpr std::size_t max_residents = FlatRows::max_records;
bool spatial_overlay(std::uint8_t version) {
    return version == with_spatial_leaves || version == with_spatial_fluids || version == with_spatial_flow;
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
    if (e.undead_family()) return false;
    if (gameplay::animal_species(e.kind) || e.command_summoned_item() || e.has_item_portal_state() || e.item_owner() || e.item_thrower()) return false;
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
           (gameplay::valid_velocity(e.velocity) || gameplay::shoved_cart(e, **bundle)) && e.piston_tick <= c.state.time && contracts::finite(e.piston_push) &&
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
                    const protocol::Bytes& bytes, std::set<std::string>* damaged, bool repair) {
    const auto name = column_name(hash);
    const auto path = root / name;
    if (fs.exists(path)) {
        // Also handles a retry after a crash before the manifest switch.
        // Leave a descriptor available even under a low open-file limit.
        if (auto ok = writes.flush(); !ok) return ok;
        auto existing = fs.read_file(path);
        if (!existing) return std::unexpected(existing.error());
        if (*existing == bytes) {
            if (damaged) damaged->erase(name); // repaired since that was found
            return {};
        }
        // Replaying the fallback can produce the exact original bytes.
        // Keep the damaged copy for diagnosis before repairing its slot.
        const auto archive = root / ("damaged-" + name);
        const bool known = damaged && damaged->contains(name);
        // The name is the hash of the content, so a mismatch proves damage
        // that nothing has reported yet. The world matters more than an
        // earlier damaged copy.
        const bool proven = damaged && repair && sha256_hex(*existing) != hash;
        if (!proven && (!known || fs.exists(archive))) return std::unexpected("conflicting column " + name);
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

struct LocalCounts {
    std::size_t entities{}, ticks{};
    [[nodiscard]] bool present() const { return entities || ticks; }
};
struct SecondaryColumn {
    std::string digest;
    LocalCounts counts;
};

struct Payloads {
    ColumnIndex columns, pristine;
    CheckpointFormat format;
    std::uint8_t version{original};
    std::size_t secondary_columns{};
    std::map<ChunkKey, SecondaryColumn> secondary_digests;
    LocalCounts secondary_state;
    std::size_t inline_count{};
    std::size_t residents{};
    std::size_t objects{};
    GeneratedOrders orders;
    std::optional<FlatRows> rows;
    StructureRows structures;
    std::vector<std::string> digests;
    LeafOverlay leaves;
};

std::expected<Payloads, std::string> write_payloads(Filesystem& fs, const Path& root, Checkpoint& c,
                                                   const ColumnIndex& previous, const std::set<ChunkKey>* dirty,
                                                   std::set<std::string>* damaged, const std::optional<FlatColumns>& flat,
                                                   bool repair = false, const ColumnIndex* pristine = nullptr) {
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
        if (current && !flat->layers.empty() && flat->structures)
            (void)result.structures.bind(c, *result.rows, flat->structures);
    }
    for (auto& level : c.state.levels) {
        const auto secondary = result.rows && current ? result.rows->secondary(level.dimension) : std::nullopt;
        if (result.rows && (level.dimension == contracts::DimensionId::overworld || secondary) &&
            !result.rows->ordered(level))
            return std::unexpected("invalid or unsorted flat snapshot");
        LeafOverlay updates;
        const auto residents_before = result.secondary_state.entities;
        std::map<ChunkPos, LevelDump> changed;
        if (auto ok = split(c, level, previous, dirty, result.columns, changed); !ok) return std::unexpected(ok.error());
        if (!level.entities.empty() && result.version == original) result.version = with_awaiting;
        const auto packed = c.packed[std::to_underlying(level.dimension)];
        // One column after another, so that few are unpacked at a time.
        while (!changed.empty()) {
            auto taken = changed.extract(changed.begin());
            const auto pos = taken.key();
            auto& column = taken.mapped();
            // Nothing has changed since the column was compared with its
            // terrain. Scheduled work is checked against the blocks again.
            const auto compared = [&]() -> const std::string* {
                if (!pristine || !dirty || dirty->contains({level.dimension, pos}) || !column.ticks.empty() ||
                    !column.turn_offs.empty()) return nullptr;
                const auto it = pristine->find({level.dimension, pos});
                return it == pristine->end() ? nullptr : &it->second;
            }();
            if (packed && !compared) {
                packed->append(pos, column.blocks);
                // The state was checked without them.
                if (!column.valid_bound_inventories(true, false)) return std::unexpected("invalid bound inventory host or order");
                if (!column.valid_spawners(true, false)) return std::unexpected("invalid spawner host or order");
                if (!column.pending_hoppers_have_blocks()) return std::unexpected("missing hopper block");
            }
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
            if (!compared && result.rows && current && level.dimension != contracts::DimensionId::overworld &&
                result.inline_count < FlatRows::max_records && column.chunks.size() == 1 &&
                FlatRows::valid_empty(column.chunks.front(), c.state.time) &&
                visit_lists(column, [](const auto& entries, auto) { return entries.empty(); })) {
                level.chunks.push_back(column.chunks.front());
                result.columns.erase({level.dimension, pos});
                ++result.secondary_columns;
                ++result.inline_count;
                continue;
            }
            std::string digest;
            // Charge both caps across all three levels. A column that
            // would exceed either cap keeps its complete external payload.
            const LocalCounts local{column.entities.size(), column.ticks.size()};
            const bool keep_entities = current &&
                local.entities <= max_residents - result.residents - result.secondary_state.entities;
            const bool room = result.rows && result.inline_count < FlatRows::max_records &&
                local.ticks <= LeafOverlay::limit - result.leaves.ticks.size() - result.secondary_state.ticks &&
                result.rows->fits(result.digests.size() + result.secondary_digests.size() + 1);
            std::vector<std::uint64_t> orders;
            auto* keep_orders = current && column.block_entities.size() <= max_residents - result.objects
                                ? &orders : nullptr;
            const auto move_entities = [&] {
                if (!orders.empty()) {
                    result.objects += orders.size();
                    result.orders.emplace(ChunkKey{level.dimension, pos}, std::move(orders));
                }
                level.entities.insert(level.entities.end(), std::make_move_iterator(column.entities.begin()),
                                      std::make_move_iterator(column.entities.end()));
            };
            const auto known = [&](const FlatRows& rows) {
                if (!compared || !rows.fits(level.chunks.size() + 1) || (!keep_entities && !column.entities.empty()) ||
                    (!keep_orders && !column.block_entities.empty())) return false;
                digest = *compared;
                if (keep_orders)
                    for (const auto& [_, object] : column.block_entities) orders.push_back(object.order);
                return true;
            };
            // Leaves and scheduled work are saved beside the digest.
            const auto keep_digest = [&](bool alone) {
                if (alone && !digest.empty()) result.pristine.insert_or_assign(ChunkKey{level.dimension, pos}, digest);
            };
            if (room && secondary && (known(*secondary) ||
                secondary->matches(column, level.chunks.size() + 1, &digest, &updates, keep_entities, keep_orders))) {
                keep_digest(!local.ticks);
                level.chunks.push_back(column.chunks.front());
                result.secondary_digests.emplace(ChunkKey{level.dimension, pos}, SecondaryColumn{std::move(digest), local});
                result.secondary_state.entities += local.entities;
                result.secondary_state.ticks += local.ticks;
                move_entities();
                result.columns.erase({level.dimension, pos});
                ++result.secondary_columns;
                ++result.inline_count;
                continue;
            }
            const auto count_here = level.chunks.size() + 1;
            const bool selected = flat && flat->structures && level.dimension == contracts::DimensionId::overworld &&
                                  column.chunks.size() == 1 && column.chunks.front().structures;
            const bool assembled = room && selected && keep_entities && keep_orders &&
                result.structures.match(*result.rows, column, count_here);
            if (assembled) {
                column.chunks.front().structures = {};
                for (const auto& [p,object] : column.block_entities) orders.push_back(object.order);
            }
            const auto leaves_before = result.leaves.blocks.size() + result.leaves.missing.size();
            if (assembled || (room && !selected && result.rows->fits(count_here, result.structures.cells()) &&
                              (known(*result.rows) || result.rows->matches(column, count_here, &digest, current ? &result.leaves : nullptr,
                                                   keep_entities, keep_orders)))) {
                keep_digest(!local.ticks && leaves_before == result.leaves.blocks.size() + result.leaves.missing.size());
                result.residents += local.entities;
                move_entities();
                if (!digest.empty()) result.digests.push_back(std::move(digest));
                // split() already checked ownership against the entire set.
                // Keep the lifecycle record in the header and no file hash.
                result.version = static_cast<std::uint8_t>(result.rows->kind());
                ++result.inline_count;
                level.chunks.push_back(column.chunks.front());
                result.columns.erase({level.dimension, pos});
                continue;
            }
            if (packed && compared) packed->append(pos, column.blocks); // no room beside the others
            const auto bytes = encode_column(column, format->base);
            if (const auto ok = decode_column(bytes, {level.dimension, pos}, format->base); !ok) return std::unexpected(ok.error());
            auto& hash = result.columns.at({level.dimension, pos});
            hash = sha256_hex(bytes);
            if (auto ok = store_column(fs, writes, root, hash, bytes, damaged, repair); !ok) return std::unexpected(ok.error());
        }
        if ((result.residents && level.dimension == contracts::DimensionId::overworld) ||
            residents_before != result.secondary_state.entities)
            std::ranges::sort(level.entities, {}, &gameplay::Entity::id);
        if (!updates.ticks.empty()) level.ticks.swap(updates.ticks);
    }
    if (result.rows && result.version == static_cast<std::uint8_t>(FlatRows::Kind::rows))
        result.structures.reduce(c.state.level(contracts::DimensionId::overworld).pending_structures);
    if (auto ok = writes.flush(); !ok) return std::unexpected(ok.error());
    if (result.leaves.settled || !result.leaves.ticks.empty()) {
        if (!result.digests.empty())
            result.version = result.leaves.flowing ? with_spatial_flow :
                             result.leaves.has_fluids() ? with_spatial_fluids : with_spatial_leaves;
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
                            std::optional<std::set<ChunkKey>> dirty, const std::optional<FlatColumns>& flat,
                            const ColumnIndex* pristine) {
    if (auto files = write_payloads(fs, root, c, previous, dirty ? &*dirty : nullptr, nullptr, flat, false, pristine); !files)
        return std::unexpected(files.error());
    return {};
}

std::expected<Generation, std::string> stage_columns(Filesystem& fs, const Path& root, std::uint64_t generation, Checkpoint c,
                                                    const ColumnIndex& previous, const std::set<ChunkKey>* dirty,
                                                    std::set<std::string>& damaged, const std::optional<FlatColumns>& flat,
                                                    bool repair, const ColumnIndex* pristine) {
    auto files = write_payloads(fs, root, c, previous, dirty, &damaged, flat, repair, pristine);
    if (!files) return std::unexpected(files.error());
    const auto header = encode_header(c, files->format);
    if (const auto ok = decode_header(header, {}); !ok) return std::unexpected(ok.error());
    protocol::Writer w;
    const auto version = files->secondary_state.present() ? with_dimension_state :
                         !files->secondary_digests.empty() ? with_dimension_terrain :
                         files->secondary_columns ? with_empty_dimensions : files->version;
    const auto wrapper = files->residents ? with_residents : version;
    const auto inner = files->objects ? with_initial_objects : wrapper;
    const auto assembled = files->objects ? with_structure_objects : with_structures;
    w.raw(protocol::as_bytes(generation_magic)).u8(files->structures.empty() ? inner : assembled)
        .i64(static_cast<std::int64_t>(generation)).prefixed_bytes(header);
    if (!files->structures.empty()) {
        if (files->version != static_cast<std::uint8_t>(FlatRows::Kind::rows))
            return std::unexpected("incompatible compact structure profile");
        w.u8(inner);
        files->structures.write(w);
    }
    if (files->objects) {
        w.u8(wrapper).varint(static_cast<std::int32_t>(files->orders.size()));
        for (const auto& [key, orders] : files->orders) {
            w.u8(static_cast<std::uint8_t>(key.dimension)).i32(key.pos.x).i32(key.pos.z)
             .varint(static_cast<std::int32_t>(orders.size()));
            for (auto order : orders) w.i64(std::bit_cast<std::int64_t>(order));
        }
    }
    if (files->residents) w.u8(version).varint(static_cast<std::int32_t>(files->residents));
    if (files->secondary_columns)
        w.u8(files->version).varint(static_cast<std::int32_t>(files->secondary_columns));
    // One marker per secondary header record in canonical level/column
    // order. Empty snapshots have no dependency on a generator.
    if (version == with_dimension_terrain || version == with_dimension_state) {
        for (const auto& level : c.state.levels) {
            if (level.dimension == contracts::DimensionId::overworld) continue;
            for (const auto& chunk : level.chunks) {
                const auto it = files->secondary_digests.find({level.dimension, chunk.pos});
                if (it == files->secondary_digests.end()) w.u8(0);
                else {
                    w.string(it->second.digest, 64);
                    if (version == with_dimension_state)
                        w.varint(static_cast<std::int32_t>(it->second.counts.entities))
                         .varint(static_cast<std::int32_t>(it->second.counts.ticks));
                }
            }
        }
    }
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
    return Generation{std::move(files->columns), w.take(), std::move(files->pristine)};
}

std::expected<Checkpoint, std::string> load_columns(const Filesystem& fs, const Path& root, std::uint64_t generation,
                                                   std::span<const std::byte> bytes, std::int32_t format, ColumnIndex& columns,
                                                   bool& unsupported, std::set<std::string>& damaged,
                                                   const TerrainLoader& terrain, const StructureLoader& structures,
                                                   const std::atomic<bool>* stop) {
    protocol::Reader r(bytes);
    const auto magic = r.raw(generation_magic.size());
    auto version = r.u8();
    const auto serial = r.i64();
    if (!magic || !std::ranges::equal(*magic, protocol::as_bytes(generation_magic)) ||
        !version || (version != with_structure_objects && version != with_structures && version != with_initial_objects && version != with_residents &&
                     !inline_dimensions(*version) && !base_generation(*version))) {
        unsupported = true;
        return std::unexpected("unsupported generation format");
    }
    // Do not replace a sealed compact generation with a fallback whose
    // data cannot represent the unsupported contents.
    const bool devices = version == with_structure_objects;
    const bool assembled = devices || version == with_structures;
    const bool initial = devices || version == with_initial_objects;
    unsupported = assembled || initial || version == with_residents || inline_dimensions(*version) || shared_generation(*version);
    if (serial != static_cast<std::int64_t>(generation)) return std::unexpected("generation number mismatch");
    const auto size = r.length(CheckpointLimits{}.max_bytes);
    if (!size) return std::unexpected("invalid world header size");
    const auto header = r.raw(*size);
    StructureRows structure_rows;
    if (assembled) {
        version = r.u8();
        // The flat start pass does not run on a spatial profile. It
        // may coexist with residents and empty secondary records.
        if (!version || (devices ? version != with_initial_objects :
            (version != with_residents && version != with_empty_dimensions &&
             version != static_cast<std::uint8_t>(FlatRows::Kind::rows))))
            return std::unexpected("invalid structure inner layout");
        if (auto read = structure_rows.read(r); !read) return std::unexpected(read.error());
    }
    GeneratedOrders orders;
    if (initial) {
        version = r.u8();
        const auto groups = r.length(FlatRows::max_records, 18);
        if (!version || (version != with_residents && !inline_dimensions(*version) && !shared_generation(*version)) ||
            !groups || !*groups) return std::unexpected("invalid generated object index");
        std::size_t total{};
        for (std::size_t i = 0; i < *groups; ++i) {
            const auto dimension = r.u8();
            const auto x = r.i32(), z = r.i32();
            const auto count = r.length(max_residents - total, 8);
            if (!dimension || !contracts::valid_dimension(*dimension) || !x || !z || !count || !*count)
                return std::unexpected("invalid generated object record");
            const ChunkKey key{static_cast<contracts::DimensionId>(*dimension), {*x, *z}};
            if (!orders.empty() && key <= orders.rbegin()->first)
                return std::unexpected("unsorted generated object index");
            auto& column = orders[key];
            total += *count;
            for (std::size_t n = 0; n < *count; ++n) {
                const auto value = r.i64();
                if (!value) return std::unexpected("truncated generated object record");
                column.push_back(std::bit_cast<std::uint64_t>(*value));
            }
        }
    }
    const bool residents = version == with_residents;
    std::size_t remaining{};
    if (residents) {
        version = r.u8();
        const auto count = r.length(max_residents, 0);
        if (!version || (!inline_dimensions(*version) && !shared_generation(*version)) || !count || !*count)
            return std::unexpected("invalid resident entity profile");
        remaining = *count;
    }
    const bool dimension_state = version == with_dimension_state;
    const bool generated_dimensions = version == with_dimension_terrain || dimension_state;
    const bool empty_dimensions = inline_dimensions(*version);
    std::vector<SecondaryColumn> secondary_hashes;
    LocalCounts totals;
    std::size_t empty_count{};
    if (empty_dimensions) {
        version = r.u8();
        // These records precede the count in the sealed header. There
        // may be no external columns or profile bytes after it.
        const auto count = r.length(FlatRows::max_records, 0);
        if (!version || !base_generation(*version) || !count || !*count)
            return std::unexpected("invalid empty dimension profile");
        empty_count = *count;
        if (generated_dimensions) {
            if (*count > r.remaining()) return std::unexpected("missing dimension terrain digests");
            for (std::size_t i = 0; i < *count; ++i) {
                auto hash = r.string(64);
                if (!hash || (!hash->empty() && (hash->size() != 64 ||
                    hash->find_first_not_of("0123456789abcdef") != std::string::npos)))
                    return std::unexpected("invalid dimension terrain digest");
                LocalCounts local;
                if (dimension_state && !hash->empty()) {
                    const auto entities = r.length(max_residents - remaining - totals.entities, 0);
                    const auto ticks = r.length(LeafOverlay::limit - totals.ticks, 0);
                    if (!entities || !ticks) return std::unexpected("invalid secondary column counts");
                    local = {*entities, *ticks};
                    totals.entities += local.entities;
                    totals.ticks += local.ticks;
                }
                secondary_hashes.push_back({std::move(*hash), local});
            }
        }
    }
    if (dimension_state && !totals.present()) return std::unexpected("unused secondary column counts");
    if (assembled && (generated_dimensions || version != static_cast<std::uint8_t>(FlatRows::Kind::rows)))
        return std::unexpected("structures need plain flat columns");
    const bool shared = shared_generation(*version);
    const auto layout = header ? checkpoint_format(*header) : CheckpointFormat{};
    if (!layout.valid() || layout.base != format) {
        unsupported = true;
        return std::unexpected("generation belongs to another checkpoint format");
    }
    if (assembled && (!layout.structures || layout.base != player_format))
        return std::unexpected("missing structure header");
    auto result = decode_header(*header, {}, false, &unsupported);
    if (assembled) unsupported = true;
    if (!result) return std::unexpected(result.error());
    unsupported = initial || empty_dimensions || shared || layout.item_portals || layout.cow_activity || layout.item_no_gravity || layout.tick_targets ||
                  layout.scoreboard || layout.bossbars || layout.mobile_cows || layout.boss_order || layout.command_storage ||
                  layout.sheep_activity || layout.chicken_activity || layout.nether_items || layout.animal_injuries || layout.column_biomes || layout.inhabited_time || layout.player_credit || layout.creature_fire || layout.restored_hurt || layout.animal_attacker || layout.animal_profile || layout.animal_traits || layout.animal_names || layout.endermite_traits || layout.creature_air || layout.fluid_targets || layout.creature_frost || layout.creature_contact || layout.zombies || layout.crossbows || layout.rockets || layout.drowned || layout.arrow_origins || layout.tridents || layout.projectile_tags || layout.ownerless_throws || layout.mob_arrows || layout.skeletons || layout.launch_data || layout.lightning || layout.piglins || layout.fish || layout.creepers || layout.clouds || layout.fishing || layout.undead_effects || layout.undead_traits || layout.mob_spawners ||
                  layout.structures || layout.root_boats || layout.difficulty_lock || layout.host_rules || layout.editors || layout.section_places || layout.tnt_lighters || layout.creature_targets || layout.rider_lists || layout.entity_extras || layout.hive_residents || layout.creature_attributes || layout.player_attributes || layout.open_doors || layout.egg_visits || layout.farm_leisure || layout.voices || layout.raider_pauses || layout.client_loading || layout.darkness || layout.sieges || layout.portal_kinds || layout.spawner_plans || layout.world_border || layout.command_tags || layout.locator || layout.walk_effects || layout.map_pins || layout.rail_seats || layout.cart_pitch || layout.cart_loot || layout.seeker_eyes || layout.pale_hearts || layout.exhibitions || layout.wall_objects || layout.trader_timer || layout.bee_hives || layout.shoulder_birds || layout.insomnia_timer || layout.golem_throws || layout.guided || layout.hero_prices || layout.invasions || layout.patrol_timer || layout.fangs || layout.pig_rides || layout.tagged_piglins || layout.equipment || layout.merchants || layout.statistics || layout.player_profile || layout.knowledge || layout.decorated_pots || layout.vaults || layout.trials || layout.conduits || layout.programs || layout.gateways || layout.catalysts || layout.minecarts || layout.shriekers || layout.sensors || layout.signs || layout.campfires || layout.husks_and_wither_skeletons || layout.cart_devices || layout.lingering_bottles || layout.boat_hulls || layout.boat_rides || layout.world_spawn || layout.lingering_clouds || layout.forced_modes || layout.small_loot || layout.wide_outputs || layout.command_carts || layout.wind_charges || layout.llama_spit || layout.visual_bolt || layout.undead_archive || layout.leashes || layout.excavations || layout.breezes || layout.ominous_items || layout.infected || layout.villagers || layout.mob_splashes || layout.cats || layout.witches || layout.ghasts || layout.blazes || layout.fireballs || layout.transit || layout.dragons || layout.end_crystals || layout.wardens || layout.endermen || layout.slimes || layout.iron_golems || layout.silverfish || layout.deferred_loot || layout.ground_roams || layout.jukeboxes || layout.item_throwers || layout.spiders || layout.section_order || layout.extra_equipment || layout.spawn_water_ambient || layout.spawn_monsters || layout.walking_injuries || layout.avatar_travel || layout.player_motion || layout.walking_flock || layout.pigs || layout.food_follow || layout.player_spawn || layout.sheared || layout.grazing || layout.player_sleep || layout.landing || layout.wild || layout.spawners || layout.adventure || layout.end_fight || layout.default_mode || layout.player_arrows || layout.arrow_injuries || layout.arrow_fire || layout.arrow_ammo || layout.fixed_wounds || layout.animal_effects || layout.item_owners || layout.animal_fractions || layout.wool_colors || layout.snowballs || layout.snow_contact || layout.eggs || layout.chicken_data || layout.animal_levels || layout.bottles || layout.pearls || layout.saved_pearls || layout.endermites || layout.farm_variants || layout.splashes || layout.splash_effects;
    auto& state = result->state;
    if (initial && ((!shared && !generated_dimensions) || layout.base != player_format ||
                    result->rules_id != contracts::portal_rules || !state.entity_namespace))
        return std::unexpected("incompatible generated objects");
    if (residents && (!shared || layout.base != player_format || result->rules_id != contracts::portal_rules ||
                      !state.entity_namespace || remaining > state.level(contracts::DimensionId::overworld).entities.size()))
        return std::unexpected("incompatible resident entity profile");
    std::optional<FlatRows> rows;
    std::vector<LevelDump::Chunk> compact;
    std::optional<LeafOverlay> canopy;
    if (shared) {
        auto kind = static_cast<FlatRows::Kind>(*version);
        if (leaf_generation(*version)) {
            const auto inner = r.u8();
            bool settled = *version == with_settled_leaves;
            const bool spatial = spatial_overlay(*version);
            const bool fluids = *version == with_spatial_fluids || *version == with_spatial_flow;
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
            canopy->flowing = *version == with_spatial_flow;
            canopy->blocks.swap(level.blocks);
            canopy->ticks.swap(level.ticks);
            if (canopy->ticks.size() > LeafOverlay::limit - totals.ticks)
                return std::unexpected("too many inline ticks across dimensions");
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
    std::optional<StructureCells> assembled_cells;
    if (assembled) {
        auto generated = structure_rows.restore(structures, *rows, *result, compact);
        if (!generated) return std::unexpected(generated.error());
        assembled_cells.emplace(std::move(*generated));
    }
    struct Generated {
        std::vector<LevelDump::Chunk> chunks;
        std::vector<std::string> digests;
        LeafOverlay updates;
    };
    std::map<ChunkKey, LocalCounts> expected;
    std::map<contracts::DimensionId, Generated> generated;
    std::optional<FlatRows> isolated;
    std::map<contracts::DimensionId, std::vector<LevelDump::Chunk>> empty;
    if (empty_dimensions) {
        if (layout.base != player_format || result->rules_id != contracts::portal_rules ||
            !state.entity_namespace || compact.size() > FlatRows::max_records - empty_count)
            return std::unexpected("incompatible empty dimension profile");
        std::size_t index{}, samples{};
        for (auto& level : state.levels) {
            if (level.dimension == contracts::DimensionId::overworld || level.chunks.empty()) continue;
            if (level.chunks.size() > empty_count) return std::unexpected("too many empty columns");
            std::optional<ChunkPos> previous;
            for (const auto& chunk : level.chunks) {
                if (!FlatRows::valid_empty(chunk, state.time) || (previous && chunk.pos <= *previous))
                    return std::unexpected("invalid empty column record");
                previous = chunk.pos;
                if (generated_dimensions && !secondary_hashes[index].digest.empty()) {
                    auto& saved = secondary_hashes[index];
                    if (saved.counts.present()) expected.emplace(ChunkKey{level.dimension, chunk.pos}, saved.counts);
                    auto& entry = generated[level.dimension];
                    entry.chunks.push_back(chunk);
                    entry.digests.push_back(std::move(saved.digest));
                    ++samples;
                } else {
                    empty[level.dimension].push_back(chunk);
                }
                ++index;
            }
            empty_count -= level.chunks.size();
            level.chunks.clear();
        }
        if (empty_count) return std::unexpected("missing empty column");
        if (generated_dimensions) {
            if (!samples) return std::unexpected("missing generated dimension records");
            // The overworld may have only edited columns or none at all.
            // In that case no shared overworld profile supplied the sampler.
            if (!rows) {
                if (!terrain) return std::unexpected("missing dimension terrain loader");
                auto source = terrain(*result);
                if (!source || !*source) return std::unexpected("missing dimension terrain source");
                FlatColumns policy;
                policy.terrain = std::move(*source);
                auto profile = FlatRows::resolve(*result, policy);
                if (!profile) return std::unexpected(profile.error());
                isolated.emplace(std::move(*profile));
            }
            const auto& root_profile = rows ? *rows : *isolated;
            if (root_profile.kind() != FlatRows::Kind::biomes || !root_profile.fits(compact.size() + samples))
                return std::unexpected("incompatible dimension terrain or too many samples");
        }
    }
    std::map<contracts::DimensionId, std::vector<gameplay::Entity>> awaiting;
    for (auto& level : state.levels) {
        const bool secondary = dimension_state && level.dimension != contracts::DimensionId::overworld;
        if (secondary && !level.ticks.empty()) {
            // No tick in the header may borrow a cell from an external
            // or literal empty column, even at identical coordinates.
            for (const auto& job : level.ticks) {
                const auto at = expected.find({level.dimension, owner(job)});
                if (job.list != contracts::TickList::fluid || at == expected.end() || !at->second.ticks)
                    return std::unexpected("unexpected secondary fluid update");
                --at->second.ticks;
            }
            generated.at(level.dimension).updates.ticks.swap(level.ticks);
        }
        if ((version != original || secondary) && !level.entities.empty()) awaiting[level.dimension].swap(level.entities);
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
        if (stop && *stop) return std::unexpected("interrupted");
        auto data = fs.read_file(root / file);
        if (!data) {
            unsupported = false;
            if (!fs.exists(root / file)) damaged.insert(file); // the next save writes it again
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
                                    canopy ? &*canopy : nullptr, &orders,
                                    assembled_cells ? &*assembled_cells : nullptr, stop); !ok)
            return std::unexpected(ok.error());
    // Wait until the external index has passed its ordering checks.
    // Every saved coordinate must have exactly one owner, including
    // while checking an entity awaiting its first load across a seam.
    for (auto& [dimension, entry] : generated) {
        const auto& root_profile = rows ? *rows : *isolated;
        auto profile = root_profile.secondary(dimension, std::move(entry.digests));
        if (!profile) return std::unexpected("missing secondary terrain");
        const auto* updates = entry.updates.ticks.empty() ? nullptr : &entry.updates;
        if (auto ok = profile->restore(state.level(dimension), entry.chunks, columns, updates, &orders, nullptr, stop); !ok)
            return std::unexpected(ok.error());
    }
    for (const auto& [dimension, records] : empty) {
        auto& chunks = state.level(dimension).chunks;
        for (const auto& chunk : records) {
            if (!columns.try_emplace(ChunkKey{dimension, chunk.pos}).second)
                return std::unexpected("duplicate empty column");
            chunks.push_back(chunk);
        }
    }
    if (!orders.empty()) return std::unexpected("unused generated object orders");
    if (initial) {
        for (const auto& level : state.levels) {
            std::set<std::uint64_t> ids;
            for (const auto& [p, box] : level.block_entities)
                if (!ids.insert(box.order).second) return std::unexpected("duplicate generated object order");
        }
    }
    bool first_load{};
    for (auto& [dimension, pending] : awaiting) {
        auto& target = state.level(dimension).entities;
        for (auto& e : pending) {
            // Only inline columns have an empty index
            // value here. A reference to a physical column cannot claim
            // a resident, and a first-load entity must lack an owner.
            const auto pos = owner(e);
            const auto it = pos ? columns.find({dimension, *pos}) : columns.end();
            if (it != columns.end() && it->second.empty()) {
                if (dimension == contracts::DimensionId::overworld) {
                    if (!remaining) return std::unexpected("too many resident entities");
                    --remaining;
                } else {
                    const auto at = expected.find(it->first);
                    if (at == expected.end() || !at->second.entities)
                        return std::unexpected("unexpected secondary resident");
                    --at->second.entities;
                }
            } else {
                if (version == original || !awaiting_first_load(*result, dimension, e, columns))
                    return std::unexpected("invalid awaiting entity");
                first_load = true;
            }
            target.push_back(std::move(e));
        }
    }
    if (version == with_awaiting && !first_load) return std::unexpected("missing awaiting entities");
    if (remaining) return std::unexpected("missing resident entities");
    if (std::ranges::any_of(expected, [](const auto& e) { return e.second.present(); }))
        return std::unexpected("missing secondary column state");
    if (auto ok = check_ids(state); !ok) return std::unexpected(ok.error());
    if (auto ok = complete_snapshot(*result, layout, &unsupported); !ok) return std::unexpected(ok.error());
    if (rows || empty_dimensions) std::erase_if(columns, [](const auto& entry) { return entry.second.empty(); });
    unsupported = false;
    return result;
}

} // namespace circuit::storage::detail
