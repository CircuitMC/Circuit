// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_attributes.hpp"
#include "anvil_schedule.hpp"
#include "anvil_tags.hpp"
#include "anvil_experiment.hpp"
#include "anvil_scores.hpp"
#include "score_criterion.hpp"
#include "anvil_command_storage.hpp"
#include "anvil_players.hpp"
#include "cart_data.hpp"
#include "../gameplay/boat.hpp"
#include "../gameplay/entity_travel.hpp"
#include "../gameplay/mount.hpp"
#include "../gameplay/rider_stack.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include "anvil_density.hpp"
#include "anvil_fight.hpp"
#include "anvil_losses.hpp"
#include "anvil_pending.hpp"
#include "anvil_item_walk.hpp"
#include "anvil_nested.hpp"
#include "anvil_projectiles.hpp"
#include "anvil_animals.hpp"
#include "anvil_locator.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/campfire.hpp>
#include "sign_data.hpp"
#include "sensor_data.hpp"
#include "command_data.hpp"
#include "editor_data.hpp"
#include <circuit/gameplay/editor_cell.hpp>
#include "trial_data.hpp"
#include "excavation_data.hpp"
#include "hive_data.hpp"
#include "heart_data.hpp"
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include "anvil_fish.hpp"
#include "anvil_enderman.hpp"
#include "anvil_village.hpp"
#include "anvil_undead.hpp"
#include "anvil_upgrade.hpp"
#include "anvil_equipped.hpp"
#include "anvil_raids.hpp"
#include "density_preset.hpp"
#include "potion_components.hpp"
#include "stew_components.hpp"
#include "block_predicate_components.hpp"
#include "item_metadata.hpp"
#include "registries.hpp"
#include "server_data.hpp"
#include "world_codec.hpp"
#include <algorithm>
#include <bit>
#include <bitset>
#include <charconv>
#include <circuit/evidence/content.hpp>
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <cmath>
#include <deque>
#include <format>
#include <fstream>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>
#include <fcntl.h>
#include <unistd.h>
#include <zlib.h>

namespace circuit::server::anvil {
namespace nbt = protocol::nbt;
using contracts::BlockPos;
using contracts::ChunkPos;
using gameplay::BlockEntity;
using gameplay::BlockState;
using gameplay::BlockType;
using gameplay::WorldDump;
using nbt::Tag;
using nbt::TagType;
namespace fs = std::filesystem;

namespace {
constexpr std::size_t sector = 4096;
constexpr std::size_t max_level_bytes = std::size_t{16} << 20;
// An item may use what is left of the shared nesting limit below the deepest
// place that holds one, an actor riding another in a chunk.
constexpr std::size_t max_item_depth = max_nbt_depth - 16;
constexpr std::int32_t level_dat_version = 19133;

// ---- bytes, compression and files -----------------------------------------

std::uint32_t be32(std::span<const std::byte> b, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) v = (v << 8) | std::to_integer<std::uint32_t>(b[at + i]);
    return v;
}
void put_be32(std::vector<std::byte>& out, std::size_t at, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) out[at + i] = static_cast<std::byte>((v >> (24 - 8 * i)) & 0xFF);
}

std::expected<std::vector<std::byte>, std::string> read_file(const fs::path& p, std::size_t max, bool* over = nullptr) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) return std::unexpected(std::format("cannot read {}", p.string()));
    const auto size = static_cast<std::size_t>(in.tellg());
    if (size > max) {
        if (over) *over = true;
        return std::unexpected(std::format("{} is larger than {} bytes", p.string(), max));
    }
    std::vector<std::byte> data(size);
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size)))
        return std::unexpected(std::format("cannot read {}", p.string()));
    return data;
}
std::expected<void, std::string> write_file(const fs::path& p, std::span<const std::byte> data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size())) || !out.flush())
        return std::unexpected(std::format("cannot write {}", p.string()));
    return {};
}

enum class NbtFile { general, forced_chunks, raids, random_sequences, flat_biomes, level, scoreboard, command_storage, player, map };

// Strict readers require one complete stream. Player files and chunks.dat
// require gzip. Other imports also accept zlib.
std::expected<std::vector<std::byte>, std::string> inflate_any(std::span<const std::byte> in, std::size_t max,
                                                               NbtFile file = NbtFile::general,
                                                               players::ReadBudget* budget = nullptr) {
    z_stream z{};
    if (inflateInit2(&z, (file == NbtFile::forced_chunks || file == NbtFile::player) ? 15 + 16 : 15 + 32) != Z_OK) return std::unexpected("inflate init failed");
    std::vector<std::byte> out;
    std::array<std::byte, 65536> buf{};
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(std::min<std::size_t>(in.size(), std::numeric_limits<uInt>::max()));
    int rc = Z_OK;
    while (rc == Z_OK) {
        z.next_out = reinterpret_cast<Bytef*>(buf.data());
        z.avail_out = static_cast<uInt>(buf.size());
        rc = inflate(&z, Z_NO_FLUSH);
        const auto n = buf.size() - z.avail_out;
        if (out.size() + n > max) {
            inflateEnd(&z);
            if (budget) budget->over = true;
            return std::unexpected(std::format("data expands beyond {} bytes", max));
        }
        if (budget) budget->remaining -= n;
        if (rc != Z_OK && rc != Z_STREAM_END) break;
        out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
        if (rc == Z_OK && n == 0 && z.avail_in == 0) break;
    }
    inflateEnd(&z);
    if (rc != Z_STREAM_END) return std::unexpected("truncated or corrupt compressed data");
    if (file != NbtFile::general && z.avail_in != 0) return std::unexpected("trailing compressed data");
    return out;
}
std::vector<std::byte> gzip(std::span<const std::byte> in) {
    z_stream z{};
    if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("anvil: deflate init failed");
    std::vector<std::byte> out(deflateBound(&z, static_cast<uLong>(in.size())) + 32);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const auto rc = deflate(&z, Z_FINISH);
    out.resize(out.size() - z.avail_out);
    deflateEnd(&z);
    if (rc != Z_STREAM_END) throw std::runtime_error("anvil: deflate failed");
    return out;
}

std::expected<Tag, std::string> parse_nbt(std::span<const std::byte> data, std::size_t max_bytes,
                                          NbtFile file = NbtFile::general, bool unique_entity_keys = false) {
    protocol::Reader r(data);
    std::string name;
    const bool unique = file == NbtFile::random_sequences || file == NbtFile::flat_biomes || file == NbtFile::level ||
                        file == NbtFile::scoreboard || file == NbtFile::raids || file == NbtFile::map || unique_entity_keys;
    auto tag = nbt::read_named(r, name, {.max_depth = max_nbt_depth, .max_bytes = max_bytes, .reject_duplicate_keys = unique});
    if (!tag || tag->type() != TagType::compound || (file != NbtFile::general && r.remaining())) return std::unexpected("malformed NBT");
    return std::move(*tag);
}
std::vector<std::byte> named_nbt(const Tag& root) {
    protocol::Writer w;
    nbt::write_named(w, "", root);
    return w.take();
}
// The named form of a file or a chunk that the importer will take back.
std::expected<std::vector<std::byte>, std::string> bounded_nbt(const Tag& root, std::size_t max_bytes, const std::string& what) {
    if (nested::nesting(root) > max_nbt_depth)
        return std::unexpected(std::format("{} is nested deeper than {} levels", what, max_nbt_depth));
    auto bytes = named_nbt(root);
    if (bytes.size() > max_bytes) return std::unexpected(std::format("{} exceeds the decoded limit of {} bytes", what, max_bytes));
    return bytes;
}

// ---- NBT access -------------------------------------------------------------

const Tag* child(const Tag& c, std::string_view key, TagType type) {
    const auto* t = c.find(key);
    return t && t->type() == type ? t : nullptr;
}
bool is_integral(TagType t) { return t == TagType::byte_ || t == TagType::short_ || t == TagType::int_ || t == TagType::long_; }
std::optional<std::int64_t> integer(const Tag& c, std::string_view key) {
    const auto* t = c.find(key);
    if (!t || !is_integral(t->type())) return std::nullopt;
    return t->integer();
}
std::optional<BlockPos> saved_position(const Tag& tag) {
    const auto x = integer(tag, "x"), y = integer(tag, "y"), z = integer(tag, "z");
    if (!x || !y || !z || !std::in_range<std::int32_t>(*x) || !std::in_range<std::int32_t>(*y) || !std::in_range<std::int32_t>(*z))
        return std::nullopt;
    return BlockPos{static_cast<std::int32_t>(*x), static_cast<std::int32_t>(*y), static_cast<std::int32_t>(*z)};
}
std::optional<double> real(const Tag& c, std::string_view key) {
    const auto* t = c.find(key);
    if (!t) return std::nullopt;
    if (t->type() == TagType::float_ || t->type() == TagType::double_) return t->real();
    if (is_integral(t->type())) return static_cast<double>(t->integer());
    return std::nullopt;
}
std::optional<std::string> text(const Tag& c, std::string_view key) {
    const auto* t = child(c, key, TagType::string);
    return t ? std::optional<std::string>(t->text()) : std::nullopt;
}
// A native throw may be missing a shooter, so owner tags and a
// customized item independently prohibit substitution by a plain ball.
bool plain_snowball(const Tag& ball) {
    if (ball.find("Owner") || ball.find("owner") || ball.find("OwnerUUID") || ball.find("weapon")) return false;
    const auto* item = ball.find("Item");
    if (ball.find("item")) {
        if (item) return false;
        item = ball.find("item");
    }
    if (!item) return true;
    if (item->type() != TagType::compound || text(*item, "id") != "minecraft:snowball" ||
        (item->find("count") && integer(*item, "count") != 1)) return false;
    return std::ranges::all_of(item->keys(), [](const auto& key) { return key == "id" || key == "count"; });
}
// The summoned-arrow model cannot represent ownership, pickup,
// weapon effects or a custom payload. Never infer a player shot from
// a partial native record.
bool plain_arrow(const Tag& arrow) {
    if (arrow.find("Owner") || arrow.find("owner") || arrow.find("OwnerUUID") || arrow.find("weapon")) return false;
    for (const auto name : {"pickup", "crit", "PierceLevel"})
        if (arrow.find(name) && integer(arrow, name) != 0) return false;
    if (arrow.find("damage") && real(arrow, "damage") != 2.0) return false;
    const auto* item = arrow.find("item");
    if (!item) return true;
    if (item->type() != TagType::compound || text(*item, "id") != "minecraft:arrow" ||
        (item->find("count") && integer(*item, "count") != 1)) return false;
    return std::ranges::all_of(item->keys(), [](const auto& key) { return key == "id" || key == "count"; });
}
// A list of exactly `n` numbers.
std::optional<std::vector<double>> numbers(const Tag& c, std::string_view key, std::size_t n) {
    const auto* t = child(c, key, TagType::list);
    if (!t || t->items().size() != n) return std::nullopt;
    std::vector<double> out;
    for (const auto& item : t->items()) {
        if (item.type() != TagType::double_ && item.type() != TagType::float_) return std::nullopt;
        out.push_back(item.real());
    }
    return out;
}

// Item rotation is a pair of float words. Do not narrow doubles or wrap angles.
std::optional<gameplay::ItemRotation> item_rotation(const Tag& tag) {
    if (tag.type() != TagType::list || tag.element() != TagType::float_ || tag.items().size() != 2) return std::nullopt;
    const gameplay::ItemRotation angles{static_cast<float>(tag.items()[0].real()), static_cast<float>(tag.items()[1].real())};
    if (!angles.finite()) return std::nullopt;
    return angles;
}

// "name[key=value,...]" with properties in key order, for the content mapping.
std::string notation_of(const Tag& state) {
    auto name = text(state, "Name").value_or("");
    const auto* props = child(state, "Properties", TagType::compound);
    if (!props || props->keys().empty()) return name;
    std::vector<std::pair<std::string, std::string>> kv;
    for (std::size_t i = 0; i < props->keys().size(); ++i)
        kv.emplace_back(props->keys()[i], props->items()[i].type() == TagType::string ? props->items()[i].text() : "?");
    std::ranges::sort(kv);
    name += '[';
    for (std::size_t i = 0; i < kv.size(); ++i) name += std::format("{}{}={}", i ? "," : "", kv[i].first, kv[i].second);
    return name + ']';
}
Tag state_tag(const protocol::BlockStateInfo& info) {
    auto t = Tag::compound();
    t.set("Name", Tag::string(std::string(info.block)));
    if (!info.properties.empty()) {
        auto props = Tag::compound();
        for (const auto& [k, v] : info.properties) props.set(k, Tag::string(v));
        t.set("Properties", std::move(props));
    }
    return t;
}

std::optional<std::string_view> file_stem(std::string_view name, std::string_view prefix, std::string_view suffix) {
    if (!name.starts_with(prefix)) return std::nullopt;
    name.remove_prefix(prefix.size());
    if (!name.ends_with(suffix)) return std::nullopt;
    name.remove_suffix(suffix.size());
    return name;
}

std::optional<std::pair<std::int32_t, std::int32_t>> region_coords(const std::string& file) {
    const auto stem = file_stem(file, "r.", ".mca");
    if (!stem) return std::nullopt;
    const auto dot = stem->find('.');
    if (dot == std::string_view::npos) return std::nullopt;
    const auto x = stem->substr(0, dot), z = stem->substr(dot + 1);
    // Ignore unrelated files before reporting overflow on either axis.
    const auto decimal = [](std::string_view number) {
        if (number.starts_with('-')) number.remove_prefix(1);
        return !number.empty() && std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; });
    };
    if (!decimal(x) || !decimal(z)) return std::nullopt;

    // All 32 slots of each axis must have a signed chunk coordinate.
    const auto axis = [&](std::string_view number) {
        std::int32_t value{};
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
        if (parsed.ec != std::errc{} || value < INT32_MIN / 32 || value > INT32_MAX / 32)
            throw std::invalid_argument(file + ": region coordinate outside the chunk address range");
        return value;
    };
    return std::pair{axis(x), axis(z)};
}

bool inside_world(ChunkPos pos) {
    constexpr auto limit = contracts::world_border / 16;
    return pos.x >= -limit && pos.x < limit && pos.z >= -limit && pos.z < limit;
}

// A new drop can wait just across the edge of a generated column. Keep
// the storage checks for first-load entities and the tighter Anvil Y range.
// Only actual terrain can supply the edge, never another waiting item.
bool waiting_item(const gameplay::Entity& e, const std::set<ChunkPos>& terrain, const contracts::WorldShape& shape,
                  std::uint64_t time) {
    if (e.kind != gameplay::EntityKind::item || e.tick_count || e.returns || e.has_item_portal_state() || e.item_owner() || e.item_thrower() ||
        gameplay::entity_payload_fault(e) ||
        e.item().age || !gameplay::valid_velocity(e.velocity) || e.piston_tick > time || !contracts::finite(e.piston_push) ||
        std::max({std::abs(e.piston_push.x), std::abs(e.piston_push.y), std::abs(e.piston_push.z)}) > 0.51)
        return false;
    const auto floor = static_cast<double>(shape.min_y) - 131072;
    const auto ceiling = static_cast<double>(shape.min_y) + shape.height + 4096;
    if (e.position.y < shape.min_y - 64.0 || e.position.y >= ceiling ||
        !(e.fall_distance >= 0 && e.fall_distance <= ceiling - floor)) return false;
    const auto cell = contracts::block_of(e.position);
    return std::ranges::any_of(contracts::horizontal_directions, [&](auto direction) {
        return terrain.contains(contracts::chunk_of(cell.relative(direction)));
    });
}

std::optional<entity::Uuid> source_uuid(const Tag& e, std::string_view field = "UUID") {
    const auto* uuid = e.type() == TagType::compound ? child(e, field, TagType::int_array) : nullptr;
    if (!uuid || uuid->array().size() != 4) return std::nullopt;
    const auto half = [&](std::size_t pos) {
        const auto hi = static_cast<std::uint32_t>(uuid->array()[pos]);
        const auto lo = static_cast<std::uint32_t>(uuid->array()[pos + 1]);
        return (static_cast<std::uint64_t>(hi) << 32) | lo;
    };
    return entity::Uuid{half(0), half(2)};
}

// Both releases persist a knot by integer coordinates, without a
// separate entity record. A missing UUID may resolve after its owner
// or a different chunk loads. Do not require it in the current region.
std::optional<gameplay::Leash> read_leash(const Tag& source, const contracts::VersionBundle& bundle) {
    const auto* raw = source.find("leash");
    if (!raw || !bundle.rules || bundle.rules->id != contracts::portal_rules) return {};
    const auto location = [](const Tag& value) -> std::optional<BlockPos> {
        if (value.type() != TagType::int_array || value.array().size() != 3) return {};
        const auto axis = [&](unsigned i) { return static_cast<std::int32_t>(value.array()[i]); };
        return BlockPos{axis(0), axis(1), axis(2)};
    };
    gameplay::Leash link;
    if (raw->type() == TagType::compound && raw->keys().size() == 1) {
        const auto uuid = source_uuid(*raw);
        if (!uuid) return {};
        link.holder = *uuid;
    } else if (auto cell = location(*raw)) link.fence = *cell;
    else return {};
    if (bundle.protocol == 772) {
        if (const auto* home = source.find("home_pos")) {
            const bool happy = text(source, "id") == "minecraft:happy_ghast";
            const auto* radius = child(source, "home_radius", TagType::int_);
            if (radius && radius->integer() == (happy ? 9 : 5)) {
                link.home = location(*home);
                if (!link.home) return {};
            }
        }
    }
    if (!link.valid()) return {};
    return link;
}

void write_leash(Tag& out, const gameplay::Entity& e, const contracts::VersionBundle& bundle) {
    const auto* link = e.leash();
    if (!link) return;
    const auto location = [](BlockPos p) { return Tag::int_array({p.x, p.y, p.z}); };
    if (link->fence) out.set("leash", location(*link->fence));
    else {
        const auto [hi, lo] = link->holder;
        auto ref = Tag::compound();
        ref.set("UUID", Tag::int_array({static_cast<std::int32_t>(hi >> 32), static_cast<std::int32_t>(hi),
                                        static_cast<std::int32_t>(lo >> 32), static_cast<std::int32_t>(lo)}));
        out.set("leash", std::move(ref));
    }
    if (bundle.protocol == 772 && link->home && e.kind != gameplay::EntityKind::happy_ghast &&
        e.kind != gameplay::EntityKind::boat) {
        out.set("home_pos", location(*link->home));
        out.set("home_radius", Tag::int_(5));
    }
}

// Owner is an untyped UUID. Resolve only a matching, loaded creature
// after importing the entire dimension, independent of region order.
using CastKey = std::pair<entity::Uuid, gameplay::EntityKind>;
std::set<CastKey> throwers(std::span<const gameplay::Entity> actors) {
    using enum gameplay::EntityKind;
    std::set<CastKey> result;
    if (std::ranges::any_of(actors, [](const auto& e) {
            return (e.kind == splash || e.kind == snowball) && e.matches_kind() &&
                   e.throwable_caster() != entity::Uuid{};
        })) {
        for (const auto& e : actors) {
            if (e.kind == witch) result.emplace(e.uuid, splash);
            if (e.kind == snow_golem) result.emplace(e.uuid, snowball);
        }
    }
    return result;
}

// ---- region files -----------------------------------------------------------

struct StoredChunk {
    ChunkPos pos;
    Tag root;
};

// Both forms have already passed the bounded native reader. Re-open the
// original compound to retain piece-specific data and unfinished terrain.
Tag saved_structures(std::span<const std::byte> bytes) {
    protocol::Reader in(bytes);
    auto root = nbt::read_network(in, {64, bytes.size(), true, 262144, 1024});
    if (!root || in.remaining() || root->type() != TagType::compound)
        throw std::logic_error("invalid retained structure data");
    return std::move(*root);
}

// Reads every chunk of one region file. Fails on any malformed entry.
// Whether a running game holds its lock on the world. It asks only: neither
// the file nor a lock of another program changes.
bool in_use(const fs::path& lock) {
    const int fd = ::open(lock.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    struct flock held{};
    held.l_type = F_WRLCK;
    held.l_whence = SEEK_SET;
    const bool taken = ::fcntl(fd, F_GETLK, &held) == 0 && held.l_type != F_UNLCK;
    ::close(fd);
    return taken;
}

// Told of each record that cannot be read. The official servers treat such a
// column as never generated, and so does the caller.
using Damaged = std::function<void(ChunkPos, const std::string& why)>;

std::expected<std::vector<StoredChunk>, std::string> read_region(const fs::path& file, std::int32_t rx, std::int32_t rz,
                                                                  std::size_t max_chunk_bytes, NbtFile mode,
                                                                  bool unique_entity_keys, const Damaged& damaged) {
    auto data = read_file(file, max_region_bytes);
    if (!data) return std::unexpected(data.error());
    const std::span<const std::byte> d(*data);
    std::vector<StoredChunk> out;
    if (d.empty()) return out; // an empty region file holds no chunks
    for (std::size_t k = 0; k < 1024; ++k) {
        // A file cut within its header has no records past the cut.
        const auto location = 4 * k + 4 <= d.size() ? be32(d, 4 * k) : 0;
        if (location == 0) continue;
        const ChunkPos pos{rx * 32 + static_cast<std::int32_t>(k % 32), rz * 32 + static_cast<std::int32_t>(k / 32)};
        const auto where = std::format("{} chunk {} {}", file.filename().string(), pos.x, pos.z);
        const auto offset = static_cast<std::size_t>(location >> 8) * sector;
        const auto room = static_cast<std::size_t>(location & 255) * sector;
        if (offset < 2 * sector || offset + 5 > d.size() || room == 0) {
            damaged(pos, "its place is outside the file");
            continue;
        }
        const auto length = be32(d, offset);
        if (length < 1 || offset + 4 + length > d.size() || 4 + std::size_t{length} > room) {
            damaged(pos, "its record is cut off");
            continue;
        }
        auto type = std::to_integer<std::uint8_t>(d[offset + 4]);
        std::vector<std::byte> external;
        std::span<const std::byte> payload = d.subspan(offset + 5, length - 1);
        if (type & 128) {
            auto ext = read_file(file.parent_path() / std::format("c.{}.{}.mcc", pos.x, pos.z), max_region_bytes);
            if (!ext) {
                damaged(pos, std::format("its file c.{}.{}.mcc cannot be read", pos.x, pos.z));
                continue;
            }
            external = std::move(*ext);
            payload = external;
            type &= 127;
        }
        std::expected<std::vector<std::byte>, std::string> raw;
        if (type == 1 || type == 2) raw = inflate_any(payload, max_chunk_bytes, mode);
        else if (type == 3) raw = std::vector<std::byte>(payload.begin(), payload.end());
        else if (type == 4) return std::unexpected(where + ": LZ4 compression is not supported; save the world with zlib");
        else {
            damaged(pos, std::format("unknown compression type {}", type));
            continue;
        }
        if (!raw) {
            damaged(pos, raw.error());
            continue;
        }
        auto root = parse_nbt(*raw, max_chunk_bytes, mode, unique_entity_keys);
        if (!root) {
            damaged(pos, root.error());
            continue;
        }
        out.push_back({pos, std::move(*root)});
    }
    return out;
}

// Writes chunks (all of one region) as a region file with zlib compression;
// a chunk over 255 sectors goes to its own c.<x>.<z>.mcc file, as does one
// that would make the region file larger than `max_region`.
std::expected<void, std::string> write_region(const fs::path& file, const std::vector<std::pair<ChunkPos, Tag>>& chunks,
                                              std::size_t max_chunk, std::size_t max_region) {
    std::vector<std::byte> out(2 * sector);
    auto left = chunks.size();
    for (const auto& [pos, root] : chunks) {
        const auto raw = bounded_nbt(root, max_chunk, std::format("{} chunk {} {}", file.filename().string(), pos.x, pos.z));
        if (!raw) return std::unexpected(raw.error());
        const auto compressed = protocol::deflate_bytes(*raw);
        const auto k = static_cast<std::size_t>((pos.x & 31) + (pos.z & 31) * 32);
        const auto offset = out.size() / sector;
        std::uint8_t type = 2;
        std::span<const std::byte> body(compressed);
        // Each chunk still to come takes at least one sector.
        --left;
        const auto grown = (out.size() + 5 + compressed.size() + sector - 1) / sector * sector + left * sector;
        if (compressed.size() + 5 > 255 * sector || grown > max_region) {
            if (auto ok = write_file(file.parent_path() / std::format("c.{}.{}.mcc", pos.x, pos.z), compressed); !ok) return ok;
            type = 2 | 128;
            body = {};
        }
        const auto start = out.size();
        out.resize(start + 5 + body.size());
        put_be32(out, start, static_cast<std::uint32_t>(body.size() + 1));
        out[start + 4] = static_cast<std::byte>(type);
        std::ranges::copy(body, out.begin() + static_cast<std::ptrdiff_t>(start + 5));
        out.resize((out.size() + sector - 1) / sector * sector);
        const auto sectors = (out.size() - start) / sector;
        if (offset > 0xFFFFFF) return std::unexpected("region file too large");
        put_be32(out, 4 * k, static_cast<std::uint32_t>((offset << 8) | sectors));
    }
    if (out.size() > max_region)
        return std::unexpected(std::format("{} exceeds the limit of {} bytes", file.filename().string(), max_region));
    return write_file(file, out);
}

// ---- content mapping ----------------------------------------------------------

bool valid_potion_scale(const Tag& scale) {
    return scale.type() == TagType::float_ && std::isfinite(scale.real()) && scale.real() >= 0;
}

class Content {
public:
    Content(const contracts::VersionBundle& bundle, const std::optional<protocol::ComponentContext>& components)
        : tables_(protocol::ContentTables::for_protocol(bundle.protocol)),
          mapping_(evidence::ContentMapping::for_game_version(bundle.game_version)),
          codec_(protocol::ComponentCodec::for_protocol(bundle.protocol)), ctx_(components ? *components : server::component_context(bundle.protocol)) {
        if (!bundle.save_conversion || !tables_ || !mapping_ || !codec_)
            throw std::invalid_argument(std::format("Anvil conversion is unavailable for {}", bundle.id));
        palette_ = BlockPalette::shared(*tables_, *mapping_);
    }
    [[nodiscard]] const protocol::ComponentContext& paintings() const noexcept { return ctx_; }
    // A component map of the save format ("minecraft:name": value, and
    // "!minecraft:name": {} for a removed default), with `extra` values
    // already in network form, as a canonical patch; the damage comes apart.
    std::expected<protocol::WirePatch, std::string> patch(const Tag* components,
                                                         std::vector<contracts::ComponentPatch::Added> extra = {},
                                                         nested::Cursor cursor = {},
                                                         PotionForm potion = PotionForm::saved) const {
        nested::Budget root;
        if (!cursor.budget) cursor.budget = &root;
        auto added = std::move(extra);
        std::vector<std::uint16_t> removed;
        std::optional<std::int32_t> damage;
        if (components) {
            if (components->type() != TagType::compound) return std::unexpected("malformed components");
            for (std::size_t i = 0; i < components->keys().size(); ++i) {
                std::string_view key = components->keys()[i];
                const bool remove = key.starts_with('!');
                if (remove) key.remove_prefix(1);
                const auto type = key.starts_with("minecraft:") ? codec_->type_id(key) : std::nullopt;
                if (!type) return std::unexpected(std::format("item component {}", key));
                const auto& raw = components->items()[i];
                const auto layout = nested::layout(codec_->type_name(*type));
                if (remove) {
                    if ((cursor.depth || layout || key == "minecraft:potion_contents" || key == "minecraft:potion_duration_scale" ||
                         key == "minecraft:suspicious_stew_effects" || key == "minecraft:instrument" ||
                         key == "minecraft:use_cooldown" || key == "minecraft:damage" ||
                         block_predicate_key(codec_->type_name(*type)) ||
                         item_metadata::accepts(codec_->type_name(*type))) &&
                        (raw.type() != TagType::compound || !raw.keys().empty()))
                        return std::unexpected(std::format("item component !{} with an invalid removal", key));
                    removed.push_back(*type);
                } else if (layout) {
                    auto value = read_nested(*layout, raw, cursor);
                    if (!value) return std::unexpected(std::format("item component {}: {}", key, value.error()));
                    added.push_back({*type, std::move(*value)});
                } else if (block_predicate_key(codec_->type_name(*type))) {
                    auto value = block_predicate_from_tag(*codec_, *type, raw, ctx_, PredicateForm::saved);
                    if (!value) return std::unexpected(std::format("item component {} with an invalid value", key));
                    added.push_back({*type, std::move(*value)});
                } else if (key == "minecraft:potion_contents" || key == "minecraft:suspicious_stew_effects") {
                    auto value = key == "minecraft:potion_contents" ? potion_from_tag(raw, potion)
                                                                   : stew_from_tag(raw, StewForm::saved);
                    if (!value) return std::unexpected(std::format("item component {} with an invalid value", key));
                    added.push_back({*type, std::move(*value)});
                } else if (key == "minecraft:damage") {
                    if (raw.type() != TagType::int_ || raw.integer() < 0 || raw.integer() > INT32_MAX)
                        return std::unexpected("item component minecraft:damage with an invalid value");
                    damage = static_cast<std::int32_t>(raw.integer());
                } else {
                    if (key == "minecraft:potion_duration_scale" && !valid_potion_scale(raw))
                        return std::unexpected("item component minecraft:potion_duration_scale with an invalid value");
                    auto value = codec_->from_save(*type, raw, ctx_);
                    if (!value) return std::unexpected(value.error());
                    added.push_back({*type, std::move(*value)});
                }
            }
        }
        // Read back as a client's would be: canonical order and typed fields.
        protocol::Writer w;
        w.varint(static_cast<std::int32_t>(added.size())).varint(static_cast<std::int32_t>(removed.size()));
        for (const auto& a : added) w.varint(a.type).raw(a.value);
        for (const auto t : removed) w.varint(t);
        protocol::Reader r(w.bytes());
        auto out = codec_->read(r, ctx_);
        if (!out) return std::unexpected(out.error());
        if (cursor.budget->used && (r.remaining() || out->rest.value_bytes() > nested::max_bytes))
            return std::unexpected("nested item byte limit");
        if (damage) out->damage = damage;
        return out;
    }
    // A text component in network form as the value of custom_name.
    std::expected<contracts::ComponentPatch::Added, std::string> custom_name(const Tag& text) const {
        const auto type = *codec_->type_id("custom_name");
        auto value = codec_->from_save(type, text, ctx_);
        if (!value) return std::unexpected(value.error());
        return contracts::ComponentPatch::Added{type, std::move(*value)};
    }
    std::expected<Tag, std::string> map_name(const contracts::Blob& name) const {
        const auto type = *codec_->type_id("custom_name");
        return codec_->to_save(type, name.bytes(), ctx_);
    }
    // Writes a patch back as a save-format component map; an error names a
    // component without a save form yet. custom_name goes to `name` instead
    // when given.
    std::expected<void, std::string> save(const contracts::ComponentPatch& patch, std::optional<std::int32_t> damage, Tag& out,
                                          std::optional<Tag>* name = nullptr, nested::Cursor cursor = {},
                                          PotionForm potion = PotionForm::saved) const {
        nested::Budget root;
        if (!cursor.budget) cursor.budget = &root;
        if (!patch.empty() && patch.protocol() != codec_->protocol())
            return std::unexpected("item components of a different protocol");
        auto c = Tag::compound();
        if (damage) c.set("minecraft:damage", Tag::int_(*damage));
        for (const auto& a : patch.added()) {
            const auto key = codec_->type_name(a.type);
            if (const auto layout = nested::layout(key)) {
                if (patch.value_bytes() > nested::max_bytes) return std::unexpected("nested item byte limit");
                const nested::Stacks stacks{*tables_, *codec_, ctx_};
                auto tag = stacks.write(*layout, a.value, cursor, [this](Tag& item, const auto& stack, nested::Cursor child) {
                    return set_components(item, stack, child);
                });
                if (!tag) return std::unexpected(std::format("item component minecraft:{}: {}", key, tag.error()));
                if (!cursor.depth) {
                    // One inverse pass checks every child and catches noncanonical values or lossy conversions.
                    nested::Budget check;
                    const auto bytes = read_nested(*layout, *tag, {&check});
                    if (!bytes || *bytes != a.value)
                        return std::unexpected(std::format("item component minecraft:{} without a lossless save form", key));
                }
                c.set(std::format("minecraft:{}", key), std::move(*tag));
                continue;
            }
            if (block_predicate_key(key)) {
                auto value = block_predicate_to_tag(*codec_, a.type, a.value, ctx_);
                if (!value) return std::unexpected(std::format("item component minecraft:{} without a lossless save form", key));
                c.set(std::format("minecraft:{}", key), std::move(*value));
                continue;
            }
            if (key == "potion_contents" || key == "suspicious_stew_effects") {
                auto value = key == "potion_contents" ? potion_to_tag(*codec_, patch, a, potion)
                                                        : stew_to_tag(*codec_, patch, a);
                if (!value) return std::unexpected(std::format("item component minecraft:{} without a lossless save form", key));
                c.set(std::format("minecraft:{}", key), std::move(*value));
                continue;
            }
            auto value = codec_->to_save(a.type, a.value, ctx_);
            if (!value) return std::unexpected(value.error());
            if (key == "potion_duration_scale" && !valid_potion_scale(*value))
                return std::unexpected("item component minecraft:potion_duration_scale with an invalid value");
            if (name && key == "custom_name") *name = std::move(*value);
            else c.set(std::format("minecraft:{}", key), std::move(*value));
        }
        for (const auto t : patch.removed()) c.set(std::format("!minecraft:{}", codec_->type_name(t)), Tag::compound());
        out = std::move(c);
        return {};
    }
    // Heads and enchanting tables store their names separately. A head
    // also has its own profile and sound (loot/kept_data).
    std::expected<void, std::string> save_placed(const contracts::ComponentPatch& patch, std::string_view type, Tag& saved) const {
        const bool head = type == "skull", table = type == "enchanting_table";
        std::optional<Tag> name;
        Tag fields;
        if (auto ok = save(patch, std::nullopt, fields, head || table ? &name : nullptr); !ok) return ok;
        if (name) saved.set(head ? "custom_name" : "CustomName", std::move(*name));
        if (head) {
            auto rest = Tag::compound();
            for (std::size_t i = 0; i < fields.keys().size(); ++i) {
                const auto& key = fields.keys()[i];
                if (key == "minecraft:profile" || key == "minecraft:note_block_sound")
                    saved.set(key.substr(10), fields.items()[i]);
                else rest.set(key, fields.items()[i]);
            }
            fields = std::move(rest);
        }
        // Only 1.21.8 includes the empty map in the default record.
        if ((!head && !table) || !fields.keys().empty()) saved.set("components", std::move(fields));
        return {};
    }
    // The stack an item tag ("id", "count", "components") describes; an error
    // names the unsupported content.
    std::expected<contracts::ItemStack, std::string> stack(const Tag& item, nested::Cursor cursor = {}) const {
        const auto id = text(item, "id").value_or("");
        const auto mapped = mapping_->item(id);
        if (!mapped) return std::unexpected("item " + id);
        const auto count = integer(item, "count").value_or(1);
        auto patch = this->patch(item.find("components"), {}, cursor, PotionForm::saved);
        if (!patch) return std::unexpected(patch.error());
        const auto damage = patch->damage;
        contracts::ItemStack s{*mapped, 0, 0, std::move(patch->rest)};
        if (count < 1 || count > contracts::max_stack_size || (!cursor.loose_count && count > gameplay::items::most_held(s)))
            return std::unexpected(std::format("item stack of {}", count));
        s.count = static_cast<std::uint8_t>(count);
        // Nested stacks must reproduce the same patch, including the
        // difference between an explicit zero and an inherited zero.
        if (!gameplay::items::assign_damage(s, codec_->protocol(), damage) ||
            (cursor.depth && damage == 0 && gameplay::items::info(s.item)->max_damage))
            return std::unexpected("item component minecraft:damage with an invalid value");
        return s;
    }
    // The "components" of an item tag for a stack; an error names a
    // component that has no save form yet.
    std::expected<void, std::string> set_components(Tag& item, const contracts::ItemStack& stack,
                                                     nested::Cursor cursor = {}) const {
        Tag c;
        const auto parts = gameplay::items::split_damage(stack);
        if (!parts) return std::unexpected("item component minecraft:damage with an invalid value");
        if (auto ok = save(parts->rest, parts->damage, c, nullptr, cursor, PotionForm::saved); !ok)
            return ok;
        if (!c.keys().empty()) item.set("components", std::move(c));
        return {};
    }
    // The stack as it can be saved and read back within `levels` of nesting.
    // Components without a lossless saved form are taken out, first from the
    // items inside it and only then from the stack. `lost` names each change.
    // A stack of another version, or whose damage contradicts its components,
    // is a fault of the state, not of one item: it comes back as it is, and
    // stops the export.
    contracts::ItemStack mend(const contracts::ItemStack& s, nested::Cursor cursor, std::size_t levels,
                              std::vector<std::string>& lost) const {
        const bool loose = cursor.loose_count;
        const auto parts = gameplay::items::split_damage(s);
        const auto& source = s.components;
        if (!parts || (!source.empty() && source.protocol() != codec_->protocol())) return s;
        std::string why;
        if (auto back = reload(s.item, s.count, parts->rest, parts->damage, cursor, levels, why)) {
            if (*back != s) lost.push_back("a value that reads back differently");
            return *back;
        }
        cursor.loose_count = true;
        contracts::ItemStack kept{s.item, s.count};
        std::vector<contracts::ComponentPatch::Added> added;
        std::vector<std::uint16_t> removed;
        std::optional<std::int32_t> damage;
        const auto attempt = [&] {
            contracts::ComponentPatch patch;
            if (!added.empty() || !removed.empty()) {
                auto checked = codec_->check(contracts::ComponentPatch::make(codec_->protocol(), added, removed, {}), ctx_);
                if (!checked) {
                    why = checked.error();
                    return false;
                }
                patch = std::move(*checked);
            }
            auto back = reload(s.item, s.count, patch, damage, cursor, levels, why);
            if (back) kept = std::move(*back);
            return back.has_value();
        };
        const auto drop = [&](std::string_view key) { lost.push_back(std::format("minecraft:{} ({})", key, why)); };
        for (const auto type : parts->rest.removed()) {
            removed.push_back(type);
            if (attempt()) continue;
            drop(std::format("{} removal", codec_->type_name(type)));
            removed.pop_back();
        }
        for (const auto& part : parts->rest.added()) {
            const auto key = codec_->type_name(part.type);
            added.push_back(part);
            if (attempt()) continue;
            if (const auto layout = nested::layout(key)) {
                std::vector<std::string> inner;
                if (auto bytes = mend_nested(*layout, part.value, cursor, levels, inner)) {
                    added.back().value = std::move(*bytes);
                    if (attempt()) {
                        for (const auto& entry : inner) lost.push_back(std::format("minecraft:{}: {}", key, entry));
                        continue;
                    }
                }
            }
            drop(key);
            added.pop_back();
        }
        if (parts->damage) {
            damage = parts->damage;
            if (!attempt()) drop("damage");
        }
        if (const auto most = gameplay::items::most_held(kept); !loose && kept.count > most) {
            lost.push_back(std::format("{} of {} items (the stack limit is {})", kept.count - most, kept.count, most));
            kept.count = static_cast<std::uint8_t>(most);
        }
        return kept;
    }
    // The same for the component map of a block entity.
    contracts::ComponentPatch mend(const contracts::ComponentPatch& source, std::vector<std::string>& lost) const {
        std::string why;
        const auto saves = [&](const contracts::ComponentPatch& patch) {
            Tag map;
            std::optional<Tag> name;
            if (auto ok = save(patch, std::nullopt, map, &name); !ok) why = ok.error();
            else if (nested::nesting(map) > max_item_depth || (name && nested::nesting(*name) > max_item_depth)) why = "nested too deep";
            else return true;
            return false;
        };
        if (source.empty() || source.protocol() != codec_->protocol() || saves(source)) return source;
        contracts::ComponentPatch kept;
        std::vector<contracts::ComponentPatch::Added> added;
        const std::vector<std::uint16_t> removed(source.removed().begin(), source.removed().end());
        const auto attempt = [&] {
            if (added.empty() && removed.empty()) return true;
            auto patch = codec_->check(contracts::ComponentPatch::make(codec_->protocol(), added, removed, {}), ctx_);
            if (!patch) why = patch.error();
            if (!patch || !saves(*patch)) return false;
            kept = std::move(*patch);
            return true;
        };
        static_cast<void>(attempt());
        for (const auto& part : source.added()) {
            added.push_back(part);
            if (attempt()) continue;
            lost.push_back(std::format("minecraft:{} ({})", codec_->type_name(part.type), why));
            added.pop_back();
        }
        return kept;
    }
    // The reference state for a stored block state, or nullopt.
    std::optional<BlockState> block(const std::string& notation) {
        if (const auto it = blocks_.find(notation); it != blocks_.end()) return it->second;
        const auto s = mapping_->block(notation);
        return blocks_[notation] = s ? std::optional<BlockState>(*s) : std::nullopt;
    }
    // A known block with a wrong property or value: the block with the default
    // there and its other properties as saved, as the official servers read it.
    std::optional<BlockState> corrected(const Tag& saved) {
        const auto name = text(saved, "Name").value_or("");
        const auto base = tables_->default_state(name);
        const auto* given = child(saved, "Properties", TagType::compound);
        if (!base) return {};
        auto current = *base;
        for (std::size_t i = 0; given && i < given->keys().size(); ++i) {
            auto properties = tables_->state(current)->properties;
            const auto field = std::ranges::find(properties, given->keys()[i], [](const auto& p) { return std::string_view(p.first); });
            if (field == properties.end() || given->items()[i].type() != TagType::string) continue;
            field->second = given->items()[i].text();
            if (const auto next = tables_->state_id(name, properties)) current = *next;
        }
        return block(*tables_->notation(current));
    }
    // A saved item without what cannot be read of it. Nothing when nothing is
    // left. `lost` names each part. The official servers leave out one unknown
    // component and keep the rest, and read a count outside 1 to 99 as 1.
    std::optional<Tag> repaired(const Tag& item, bool loose, std::vector<std::string>& lost) const {
        if (stack(item, {.loose_count = loose})) return item;
        const auto id = text(item, "id").value_or("");
        const auto kind = this->item(id);
        if (!kind) {
            lost.push_back("item " + (id.empty() ? "without an id" : id));
            return {};
        }
        auto out = item;
        const auto count = integer(item, "count");
        if (item.find("count") && (!count || *count < 1 || *count > contracts::max_stack_size)) {
            lost.push_back(std::format("item count {}", count ? std::to_string(*count) : "of another type"));
            out.set("count", Tag::int_(1));
        }
        const auto reads = [&](const Tag& map) { return patch(&map, {}, {}, PotionForm::saved).has_value(); };
        if (const auto* parts = item.find("components")) {
            auto kept = Tag::compound();
            if (parts->type() != TagType::compound) lost.push_back("item components of another type");
            else for (std::size_t i = 0; i < parts->keys().size(); ++i) {
                const auto& key = parts->keys()[i];
                auto alone = Tag::compound();
                alone.set(key, parts->items()[i]);
                if (!reads(alone)) {
                    std::vector<std::string> inner;
                    const auto rest = repaired_nested(key, parts->items()[i], inner);
                    if (rest) alone.set(key, *rest);
                    if (!rest || !reads(alone)) {
                        lost.push_back("item component " + key);
                        continue;
                    }
                    for (auto& part : inner) lost.push_back(std::move(part));
                }
                kept.set(key, *alone.find(key));
            }
            out.set("components", std::move(kept));
        }
        auto read = stack(out, {.loose_count = true});
        if (!read) {
            lost.push_back(read.error());
            return {};
        }
        if (const auto most = gameplay::items::most_held(*read); !loose && read->count > most) {
            lost.push_back(std::format("item count above {}", most));
            out.set("count", Tag::int_(most));
        }
        return out;
    }
    // Every item anywhere in a record, repaired. A lost one leaves its list,
    // or an empty place where the position in a list counts.
    std::optional<Tag> repaired_items(const Tag& value, std::vector<std::string>& lost, bool placed = false) const {
        if (value.type() == TagType::list) {
            auto out = Tag::list(value.element());
            for (const auto& entry : value.items()) {
                if (entry.type() != TagType::compound && entry.type() != TagType::list) out.push(entry);
                else if (auto kept = repaired_items(entry, lost)) out.push(std::move(*kept));
                else if (placed) out.push(Tag::compound());
            }
            return out;
        }
        if (value.type() != TagType::compound) return value;
        const auto* id = value.find("id");
        if (id && id->type() == TagType::string && (value.find("count") || value.find("components")))
            return repaired(value, true, lost);
        auto out = Tag::compound();
        for (std::size_t i = 0; i < value.keys().size(); ++i) {
            const auto& key = value.keys()[i];
            if (key == "Passengers" || key == "Brain") {
                out.set(key, value.items()[i]);
                continue;
            }
            auto kept = repaired_items(value.items()[i], lost, key == "HandItems" || key == "ArmorItems");
            // An offer without its price or its goods is no offer.
            if (!kept && (key == "buy" || key == "sell")) return {};
            if (kept) out.set(key, std::move(*kept));
        }
        return out;
    }

    // A stand-in of the same coarse shape for an unsupported block.
    std::optional<BlockState> substitute(const std::string& name) const {
        const auto shape = tables_->shape(name);
        if (!shape) return std::nullopt;
        switch (*shape) {
        case protocol::BlockShape::empty: return gameplay::blocks::air();
        case protocol::BlockShape::unbreakable: return gameplay::blocks::obsidian();
        case protocol::BlockShape::opaque: return gameplay::blocks::stone();
        case protocol::BlockShape::translucent: return gameplay::blocks::glass();
        }
        return std::nullopt;
    }
    // Resolve the saved block name independently of the current cell.
    std::optional<BlockState> tick_state(const std::string& name) {
        if (const auto id = tables_->default_state(name)) return block(*tables_->notation(*id));
        return std::nullopt;
    }
    std::optional<std::uint16_t> item(const std::string& name) const {
        const auto i = mapping_->item(name);
        return i ? std::optional<std::uint16_t>(*i) : std::nullopt;
    }
    std::string item_name(std::uint16_t item) const { return mapping_->item_name(item); }
    protocol::BlockStateInfo info(BlockState s, const NeighborLookup& at, BlockPos p) const {
        return *tables_->state(display_state(*palette_, at, p, s));
    }
    protocol::BlockStateInfo info(BlockState s) const { return *tables_->state(palette_->wire(s)); }
    std::string block_name(BlockState s) const { return protocol::parse_notation(mapping_->notation(s))->first; }

private:
    // What the importer makes of a stack with these components, or why it
    // cannot be saved. Leaves the budget of `cursor` as it was.
    std::optional<contracts::ItemStack> reload(std::uint16_t id, std::uint8_t count, const contracts::ComponentPatch& patch,
                                               std::optional<std::int32_t> damage, nested::Cursor cursor, std::size_t levels,
                                               std::string& why) const {
        const auto budget = cursor.budget ? *cursor.budget : nested::Budget{};
        auto left = budget;
        cursor.budget = &left;
        auto item = Tag::compound();
        item.set("id", Tag::string(item_name(id)));
        item.set("count", Tag::int_(count));
        Tag map;
        if (auto ok = save(patch, damage, map, nullptr, cursor, PotionForm::saved); !ok) {
            why = ok.error();
            return {};
        }
        if (!map.keys().empty()) item.set("components", std::move(map));
        if (nested::nesting(item) > levels) {
            why = "nested too deep";
            return {};
        }
        left = budget;
        auto back = stack(item, cursor);
        if (back) return std::move(*back);
        why = back.error();
        return {};
    }
    // The value of a component that holds items, with each of them mended.
    std::optional<protocol::Bytes> mend_nested(nested::Layout layout, std::span<const std::byte> value, nested::Cursor cursor,
                                               std::size_t levels, std::vector<std::string>& lost) const {
        // components, the component, its row and the item in it
        constexpr std::size_t between = 4;
        const auto budget = cursor.budget ? *cursor.budget : nested::Budget{};
        auto left = budget;
        cursor.budget = &left;
        cursor.lost = &lost;
        const nested::Stacks stacks{*tables_, *codec_, ctx_};
        auto tag = stacks.write(layout, value, cursor, [&](Tag& item, const auto& stack, nested::Cursor child) {
            std::vector<std::string> inner;
            child.lost = nullptr;
            const auto good = mend(stack, child, levels > between ? levels - between : 0, inner);
            for (const auto& entry : inner) lost.push_back(std::format("{}: {}", item_name(stack.item), entry));
            item.set("count", Tag::int_(good.count));
            return set_components(item, good, child);
        });
        if (!tag) return {};
        left = budget;
        cursor.lost = nullptr;
        auto bytes = read_nested(layout, *tag, cursor);
        if (!bytes) return {};
        return std::move(*bytes);
    }
    std::expected<protocol::Bytes, std::string> read_nested(nested::Layout layout, const Tag& value,
                                                               nested::Cursor cursor) const {
        const nested::Stacks stacks{*tables_, *codec_, ctx_};
        return stacks.read(layout, value, cursor, [this](const Tag& item, nested::Cursor child) {
            return stack(item, child);
        });
    }

    // The value of a component that holds items, each of them repaired.
    std::optional<Tag> repaired_nested(std::string_view key, const Tag& value, std::vector<std::string>& lost) const {
        if (key == "minecraft:use_remainder") return repaired(value, true, lost);
        const bool slots = key == "minecraft:container";
        if ((!slots && key != "minecraft:bundle_contents" && key != "minecraft:charged_projectiles") ||
            value.type() != TagType::list) return {};
        auto out = Tag::list(value.element());
        for (const auto& row : value.items()) {
            const auto* inner = slots ? child(row, "item", TagType::compound) : &row;
            auto item = inner && inner->type() == TagType::compound ? repaired(*inner, true, lost) : std::nullopt;
            if (!item) continue;
            if (slots) {
                auto entry = row;
                entry.set("item", std::move(*item));
                out.push(std::move(entry));
            } else out.push(std::move(*item));
        }
        return out;
    }

    const protocol::ContentTables* tables_;
    const evidence::ContentMapping* mapping_;
    const protocol::ComponentCodec* codec_;
    protocol::ComponentContext ctx_;
    std::shared_ptr<const BlockPalette> palette_;
    std::unordered_map<std::string, std::optional<BlockState>> blocks_;
};

std::expected<protocol::Bytes, std::string> read_player(const fs::path& path, std::size_t max, bool compressed,
                                                        players::ReadBudget& budget) {
    max = std::min(max, budget.remaining);
    auto bytes = read_file(path, std::min<std::size_t>(max, std::numeric_limits<uInt>::max()), &budget.over);
    if (!bytes) return bytes;
    if (compressed) return inflate_any(*bytes, max, NbtFile::player, &budget);
    budget.remaining -= bytes->size();
    return bytes;
}

std::expected<void, std::string>
write_player(const fs::path& path, std::span<const std::byte> bytes, std::size_t max, bool compressed) {
    if (!compressed) return write_file(path, bytes);
    if (bytes.size() > std::numeric_limits<uInt>::max()) return std::unexpected("player data exceeds gzip limit");
    const auto encoded = gzip(bytes);
    if (encoded.size() > max) return std::unexpected("compressed player data exceeds byte limit");
    return write_file(path, encoded);
}

projectiles::Stacks living_stacks(const Content& content) {
    return {
        [&](const Tag& item) -> std::optional<contracts::ItemStack> {
            auto parsed = content.stack(item, {.loose_count = true});
            if (!parsed) return {};
            return std::move(*parsed);
        },
        [&](const contracts::ItemStack& stack) -> std::optional<Tag> {
            auto item = Tag::compound();
            item.set("id", Tag::string(content.item_name(stack.item)));
            item.set("count", Tag::int_(stack.count));
            if (!content.set_components(item, stack, {.loose_count = true})) return {};
            return item;
        },
        {}, {}
    };
}

projectiles::Stacks projectile_stacks(Content& content) {
    auto codecs = living_stacks(content);
    codecs.block = [&](const Tag& state) { return content.block(notation_of(state)); };
    codecs.state = [&](BlockState state) { return state_tag(content.info(state)); };
    codecs.painting = content.paintings().painting;
    codecs.painting_name = content.paintings().painting_name;
    return codecs;
}

// Livestock carry one text component and an independent visibility bit.
// Use the release's component codec in both directions. In particular,
// a 1.21.4 name has a JSON layer that a 1.21.8 string does not have.
std::optional<Tag> saved_animal_name(const Content& content, const contracts::ComponentPatch& patch) {
    if (patch.empty() || !gameplay::AnimalName::valid_text(patch)) return {};
    Tag extra;
    std::optional<Tag> name;
    if (!content.save(patch, std::nullopt, extra, &name) || !name || !extra.keys().empty()) return {};
    const auto check = content.custom_name(*name);
    if (!check || *check != patch.added().front()) return {};
    return name;
}

bool read_cart(const Content& content, gameplay::Entity& out, const Tag& source, gameplay::CartType type,
               const contracts::VersionBundle& bundle) {
    const auto bit = [&](std::string_view key) {
        const auto* value = source.find(key);
        return !value || *value == Tag::byte(0) || *value == Tag::byte(1);
    };
    const bool boat = out.kind == gameplay::EntityKind::boat;
    if (!bit("HasTicked") || !bit("FlippedRotation") || !bit("OnGround")) return false;
    for (const auto key : {"Invulnerable", "NoGravity", "Silent", "Glowing", "CustomNameVisible"})
        if (!bit(key) || (!boat && integer(source, key).value_or(0))) return false;
    if (!bit("CustomDisplayTile") || integer(source, "CustomDisplayTile").value_or(0) ||
        source.find("DisplayState") || (!boat && type != gameplay::CartType::passenger && source.find("Passengers")) || source.find("Tags")) return false;
    if (boat) {
        auto& h = out.boat();
        if (source.find("HasTicked") || source.find("FlippedRotation") || source.find("Type")) return false;
        if (source.find("Rotation")) {
            const auto angles = numbers(source, "Rotation", 2);
            if (!angles || !std::isfinite((*angles)[0]) || !(std::abs((*angles)[1]) <= 90.)) return false;
            h.yaw = static_cast<float>(std::fmod((*angles)[0], 360.));
            h.fittings.pitch = static_cast<float>((*angles)[1]);
        }
        h.fittings.invulnerable = integer(source, "Invulnerable").value_or(0);
        h.fittings.silent = integer(source, "Silent").value_or(0);
        h.fittings.glowing = integer(source, "Glowing").value_or(0);
        h.fittings.no_gravity = integer(source, "NoGravity").value_or(0);
        h.fittings.name_visible = integer(source, "CustomNameVisible").value_or(0);
        const auto fire = integer(source, "Fire").value_or(bundle.protocol == 769 ? -1 : 0);
        if (fire && !(bundle.protocol == 769 && fire == -1)) return false;
        h.fittings.fresh_fire = bundle.protocol == 769 && !fire;
    }
    contracts::CartSummon raw;
    if (!cart_data::load(raw, type, source, bundle.protocol, [&](const Tag& item) {
            return content.stack(item);
        }, [&](const Tag& tag) -> std::optional<contracts::ComponentPatch> {
            const auto name = content.custom_name(tag);
            if (!name) return {};
            auto patch = content.patch(nullptr, {*name});
            if (!patch || patch->damage || !saved_animal_name(content, patch->rest)) return {};
            return std::move(patch->rest);
        })) return false;
    if (!boat) {
        out.minecart().flipped = integer(source, "FlippedRotation").value_or(0) != 0;
        out.tick_count = integer(source, "HasTicked").value_or(0) != 0;
    }
    if (type == gameplay::CartType::passenger && raw.name.empty()) return true;
    gameplay::CartData data;
    data.type = type;
    data.disabled = raw.disabled;
    data.slots = std::move(raw.slots);
    if (raw.loot) data.loot = {gameplay::DeferredLoot::Table::named, raw.loot->seed, std::move(raw.loot->table)};
    data.cage = raw.cage;
    data.device = raw.device;
    data.name = std::move(raw.name);
    out.vehicle_load() = gameplay::CartRecord(std::move(data));
    return out.supports_cart(bundle);
}

std::optional<gameplay::Entity> read_animal(const Content& content, const Tag& source, auto&& read_body) {
    const auto* name = source.find("CustomName");
    const auto* visible = source.find("CustomNameVisible");
    if (!name && !visible) return read_body(source);
    if (visible && *visible != Tag::byte(1)) return {};
    contracts::ComponentPatch text;
    if (name) {
        auto value = content.custom_name(*name);
        if (!value) return {};
        auto patch = content.patch(nullptr, {*value});
        if (!patch || patch->damage) return {};
        text = std::move(patch->rest);
        // The 769 codec checks the JSON schema, duplicate keys and
        // canonical component bytes. Key order can change on export.
        // For 772 also compare each NBT type and ordered list element.
        const auto saved = saved_animal_name(content, text);
        if (!saved || text.added().front() != *value ||
            (text.protocol() == 772 && nbt::canonical(*saved) != nbt::canonical(*name))) return {};
    }
    // The same closed schema checks every remaining field. In particular
    // an imported name does not imply that a name tag made it persistent.
    auto body = Tag::compound();
    for (std::size_t i = 0; i < source.keys().size(); ++i) {
        const auto& key = source.keys()[i];
        if (key != "CustomName" && key != "CustomNameVisible") body.set(key, source.items()[i]);
    }
    auto actor = read_body(body);
    if (!actor || !actor->set_animal_name(std::move(text), visible != nullptr)) return {};
    return actor;
}

bool write_animal_name(const Content& content, Tag& out, const gameplay::Entity& actor) {
    if (!actor.animal_name().empty()) {
        auto name = saved_animal_name(content, actor.animal_name());
        if (!name) return false;
        out.set("CustomName", std::move(*name));
    }
    if (actor.animal_name_visible()) out.set("CustomNameVisible", Tag::boolean(true));
    return true;
}

players::Items player_items(const Content& content) {
    return {
        [&](const Tag& item) { return content.stack(item); },
        [&](const contracts::ItemStack& stack) -> std::expected<Tag, std::string> {
            auto item = Tag::compound();
            item.set("id", Tag::string(content.item_name(stack.item)));
            item.set("count", Tag::int_(stack.count));
            if (auto ok = content.set_components(item, stack); !ok) return std::unexpected(ok.error());
            return item;
        },
        [&](const Tag& source, const players::Items::Body& body) { return read_animal(content, source, body); },
        [&](Tag& out, const gameplay::Entity& actor) { return write_animal_name(content, out, actor); }
    };
}

// ---- import -------------------------------------------------------------------

constexpr std::string_view plains = "minecraft:plains";
constexpr std::string_view empty_biome = "minecraft:the_void";

// SpawnAngle is written as a Float. Accept wider numeric tags only if
// the number survives that conversion. Converting a Long through double
// first can erase low bits before the Float check.
std::optional<float> spawn_angle(const Tag& level) {
    const auto* tag = level.find("SpawnAngle");
    if (!tag) return 0.f;
    const auto value = real(level, "SpawnAngle");
    if (!value || !std::isfinite(*value) || std::abs(*value) > std::numeric_limits<float>::max())
        return std::nullopt;
    if (is_integral(tag->type()) && (*value >= 0x1p63 || static_cast<std::int64_t>(*value) != tag->integer()))
        return std::nullopt;
    const auto angle = static_cast<float>(*value);
    if (angle != *value) return std::nullopt;
    return angle;
}

// A missing field has its default. At rest the target is ignored (both
// official servers). They cannot load a negative diameter, and neither do we.
// Every other value they load is brought into the range that a border can have.
std::optional<contracts::WorldBorder> read_border(const Tag& level) {
    contracts::WorldBorder border;
    bool good = true;
    const auto field = [&](std::string_view key, double fallback) {
        if (!level.find(key)) return fallback;
        const auto value = real(level, key);
        if (!value || !std::isfinite(*value)) good = false;
        return value.value_or(fallback) + 0.;
    };
    const auto whole = [&](std::string_view key, std::int32_t fallback) {
        const auto value = field(key, fallback);
        if (!(value >= INT32_MIN && value <= INT32_MAX)) good = false;
        return good ? static_cast<std::int32_t>(value) : fallback;
    };
    constexpr auto farthest = contracts::WorldBorder::farthest;
    border.x = std::clamp(field("BorderCenterX", 0), -farthest, farthest);
    border.z = std::clamp(field("BorderCenterZ", 0), -farthest, farthest);
    using Border = contracts::WorldBorder;
    border.rest(std::min(field("BorderSize", Border::widest), Border::longest));
    border.damage = std::clamp(field("BorderDamagePerBlock", border.damage), -Border::strongest, Border::strongest);
    border.buffer = std::clamp(field("BorderSafeZone", border.buffer), -Border::strongest, Border::strongest);
    border.warning_blocks = whole("BorderWarningBlocks", border.warning_blocks);
    border.warning_seconds = whole("BorderWarningTime", border.warning_seconds);
    if (const auto* time = level.find("BorderSizeLerpTime")) {
        if (!is_integral(time->type())) good = false;
        else if (time->integer() > 0) border.move(std::clamp(field("BorderSizeLerpTarget", border.to), 0., Border::longest),
                                                    std::min(time->integer(), Border::slowest));
    }
    if (!good || !border.valid()) return std::nullopt;
    return border;
}

bool valid_void_spawn(BlockPos ground, const contracts::WorldShape& world, const gameplay::VoidPreset& preset) {
    return contracts::within_border(ground) &&
           static_cast<std::int64_t>(ground.y) - world.min_y == (preset.start_platform ? 3 : -1);
}

bool known_biome(const contracts::VersionBundle& bundle, std::string_view id) {
    const auto* registries = synced_registries(bundle.schema.registries);
    return registries && id.starts_with("minecraft:") && registry_index(*registries, "minecraft:worldgen/biome", id).has_value();
}

std::expected<void, std::string> read_structure_settings(const Tag& gen, gameplay::StructureSettings& out) {
    if (gen.find("generate_features")) {
        const auto* flag = child(gen, "generate_features", TagType::byte_);
        if (!flag || (flag->integer() != 0 && flag->integer() != 1))
            return std::unexpected("level.dat: invalid structure generation flag");
        out.generate = flag->integer() != 0;
    }
    const auto* dimensions = child(gen, "dimensions", TagType::compound);
    const auto* level = dimensions ? child(*dimensions, "minecraft:overworld", TagType::compound) : nullptr;
    const auto* source = level ? child(*level, "generator", TagType::compound) : nullptr;
    if (!source || text(*source, "type") != "minecraft:flat") return {};
    const auto* settings = child(*source, "settings", TagType::compound);
    if (!settings) return {};
    if (!settings->find("structure_overrides")) {
        const auto* layers = child(*settings, "layers", TagType::list);
        // VoidPreset already carries the exact presence bit.
        out.inherit_flat = layers && !layers->items().empty();
        return {};
    }
    if (const auto* one = child(*settings, "structure_overrides", TagType::string)) {
        out.scalar = true;
        out.flat_sets.push_back(one->text());
        if (!out.valid()) return std::unexpected("level.dat: invalid structure set");
        return {};
    }
    const auto* ids = child(*settings, "structure_overrides", TagType::list);
    if (!ids || ids->items().size() > gameplay::StructureSettings::max_sets ||
        (ids->element() != TagType::string && !(ids->element() == TagType::end && ids->items().empty())))
        return std::unexpected("level.dat: invalid structure set list");
    for (const auto& id : ids->items()) out.flat_sets.push_back(id.text());
    if (!out.valid()) return std::unexpected("level.dat: duplicate or invalid structure set");
    return {};
}

// For nonempty terrain keep the legacy warning when a reader cannot
// retain the generator. Empty terrain needs an explicit preset reader.
std::expected<void, std::string> read_flat_layers(const Tag& gen, const contracts::VersionBundle& bundle,
                                                   const ImportOptions& options, ImportReport& report) {
    const auto disabled = [](const Tag& tag, std::string_view key) {
        const auto* flag = child(tag, key, TagType::byte_);
        return flag && flag->integer() == 0;
    };
    const auto* dimensions = child(gen, "dimensions", TagType::compound);
    const auto* overworld = dimensions ? child(*dimensions, "minecraft:overworld", TagType::compound) : nullptr;
    const auto* generator = overworld ? child(*overworld, "generator", TagType::compound) : nullptr;
    const auto* settings = generator ? child(*generator, "settings", TagType::compound) : nullptr;
    if (!settings) return {};
    const bool flat = text(*overworld, "type") == "minecraft:overworld" && text(*generator, "type") == "minecraft:flat";
    const auto* biome = child(*settings, "biome", TagType::string);
    const auto* layers = child(*settings, "layers", TagType::list);
    const auto* structures = child(*settings, "structure_overrides", TagType::list);
    // An omitted generator would silently reintroduce a floor. Recognize
    // the empty list before any of the legacy generator fallbacks.
    if ((layers && layers->items().empty()) || (!layers && biome && biome->text() == empty_biome)) {
        if (!options.read_empty_flat || !options.read_flat_biome)
            return std::unexpected("level.dat: empty flat terrain requires a void preset reader");
        const auto* features = child(*settings, "features", TagType::byte_);
        const bool platform = features && features->integer() == 1;
        if (platform && !options.read_void_platform)
            return std::unexpected("level.dat: the void start platform needs a feature-aware reader");
        const bool explicit_list = settings->find("structure_overrides") != nullptr;
        const auto empty_list = [](const Tag* list, TagType type) {
            return list && list->items().empty() && (list->element() == TagType::end || list->element() == type);
        };
        if (!flat || !biome || biome->text() != empty_biome || !known_biome(bundle, biome->text()) ||
            !empty_list(layers, TagType::compound) || settings->keys().size() != (explicit_list ? 5u : 4u) ||
            (explicit_list && report.structures.flat_sets.empty() && !empty_list(structures, TagType::string)) ||
            (!report.structures.generate && !disabled(gen, "generate_features")) || (!report.bonus_chest && !disabled(gen, "bonus_chest")) ||
            (!platform && !disabled(*settings, "features")) || !disabled(*settings, "lakes") ||
            (gen.find("seed") && !integer(gen, "seed")))
            return std::unexpected("level.dat: unsupported empty flat generator");
        report.void_preset = gameplay::VoidPreset{explicit_list, platform};
        report.flat_biome = biome->text();
        return {};
    }
    if (!flat) return {};
    if (options.read_flat_biome && (!biome || !known_biome(bundle, biome->text())))
        return std::unexpected("level.dat: missing or unknown flat biome");
    if (!biome || (!options.read_flat_biome && biome->text() != plains)) return {};
    const auto unsupported = [&]() -> std::expected<void, std::string> {
        if (biome->text() != plains) return std::unexpected("level.dat: unsupported generator for a fixed non-plains biome");
        return {};
    };
    if (settings->keys().size() != (report.structures.inherit_flat ? 4u : 5u) ||
        (!report.structures.generate && !disabled(gen, "generate_features")) || (!report.bonus_chest && !disabled(gen, "bonus_chest")) ||
        !disabled(*settings, "features") || !disabled(*settings, "lakes"))
        return unsupported();

    if ((!report.structures.inherit_flat && !report.structures.scalar &&
         (!structures || structures->items().size() != report.structures.flat_sets.size())) ||
        !layers || layers->element() != TagType::compound ||
        layers->items().size() > static_cast<std::size_t>(bundle.world.height - 2))
        return unsupported();
    gameplay::FlatLayers result;
    for (const auto& layer : layers->items()) {
        const auto* name = child(layer, "block", TagType::string);
        const auto* height = child(layer, "height", TagType::int_);
        if (!name || !height || layer.keys().size() != 2) return unsupported();
        result.push_back({name->text(), static_cast<std::int32_t>(height->integer())});
    }
    if (!gameplay::expand_flat_layers(bundle, result)) return unsupported();
    report.flat_layers = std::move(result);
    report.flat_biome = biome->text();
    return {};
}

// Match every stored quart cell with its generator, including sections
// without blocks. Anvil always uses a local palette, even above 8 entries.
// Convert named section palettes to a stable column palette. Compare
// the decoded cells to the generator before retaining an override.
// Different local palette orders can encode the same biome volume.
std::expected<gameplay::ColumnBiomes, std::string> import_biomes(
    const contracts::VersionBundle& bundle, contracts::DimensionId dim, ChunkPos pos, const Tag* sections,
    std::string_view fallback, const gameplay::BiomeField::Handle& source, std::set<std::string_view>* unknown = nullptr) {
    const auto shape = bundle.shape(dim);
    const auto count = static_cast<std::size_t>(shape.sections());
    if (!sections || sections->element() != TagType::compound || sections->items().size() < count ||
        sections->items().size() > count + 2)
        return std::unexpected("incomplete saved biome sections");
    std::vector<std::string_view> cells(count * 64);
    std::vector<bool> seen(count + 2);
    for (const auto& section : sections->items()) {
        const auto* y = child(section, "Y", TagType::byte_);
        if (!y) return std::unexpected("invalid biome section height");
        const auto index = y->integer() - (shape.min_y >> 4) + 1;
        if (index < 0 || std::cmp_greater(index, count + 1) || seen[index])
            return std::unexpected("duplicate or misplaced biome section");
        seen[index] = true;
        if (index == 0 || std::cmp_equal(index, count + 1)) {
            if (section.keys().size() < 2) return std::unexpected("empty section outside biome bounds");
            for (const auto& key : section.keys()) {
                if (key == "Y") continue;
                const auto* light = child(section, key, TagType::byte_array);
                if ((key != "BlockLight" && key != "SkyLight") || !light || light->array().size() != 2048)
                    return std::unexpected("invalid section outside biome bounds");
            }
            continue;
        }
        const auto* data = child(section, "biomes", TagType::compound);
        const auto* palette = data ? child(*data, "palette", TagType::list) : nullptr;
        if (!palette || palette->element() != TagType::string || palette->items().empty() || palette->items().size() > 64)
            return std::unexpected("invalid saved biome palette");
        const auto& values = palette->items();
        std::array<std::string_view, 64> names{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            names[i] = values[i].text();
            const bool known = known_biome(bundle, names[i]);
            if ((!known && !unknown) || std::find(names.begin(), names.begin() + i, names[i]) != names.begin() + i)
                return std::unexpected("unknown or repeated biome in section palette");
            if (!known) unknown->insert(names[i]);
        }
        if (unknown)
            for (auto& name : std::span(names).first(values.size()))
                if (unknown->contains(name)) name = plains;
        auto dest = std::span(cells).subspan(static_cast<std::size_t>(index - 1) * 64, 64);
        if (values.size() == 1) {
            if (data->keys().size() != 1) return std::unexpected("unexpected singleton biome data");
            std::ranges::fill(dest, names[0]);
            continue;
        }
        const auto* words = child(*data, "data", TagType::long_array);
        const auto bits = std::bit_width(values.size() - 1);
        const auto stride = std::size_t{64} / bits;
        if (data->keys().size() != 2 || !words || words->array().size() != 1 + 63 / stride)
            return std::unexpected("invalid saved biome length");
        std::size_t n = 0;
        for (const auto word : words->array()) {
            auto remaining = static_cast<std::uint64_t>(word);
            for (std::size_t i = 0; i < stride && n < dest.size(); ++i) {
                const auto key = remaining & ((std::uint64_t{1} << bits) - 1);
                if (key >= values.size()) return std::unexpected("invalid saved biome index");
                dest[n++] = names[key];
                remaining >>= bits;
            }
            if (remaining) return std::unexpected("nonzero biome padding");
        }
    }
    if (std::ranges::find(cells, std::string_view{}) != cells.end())
        return std::unexpected("missing saved biome section");
    if (source) {
        const auto generated = source->column(pos);
        const auto palette = source->palette();
        if (std::ranges::equal(cells, generated, {}, {}, [&](auto i) { return std::string_view{palette[i]}; }))
            return gameplay::ColumnBiomes{};
    } else if (std::ranges::all_of(cells, [&](auto key) { return key == fallback; })) {
        return gameplay::ColumnBiomes{};
    }
    std::set<std::string_view> distinct(cells.begin(), cells.end());
    if (distinct.size() > 256) return std::unexpected("too many saved biomes");
    std::vector<std::string> keys(distinct.begin(), distinct.end());
    gameplay::BiomeField::Cells indices;
    if (keys.size() > 1) {
        indices.reserve(cells.size());
        for (const auto key : cells)
            indices.push_back(static_cast<std::uint8_t>(std::ranges::lower_bound(keys, key) - keys.begin()));
    }
    return gameplay::ColumnBiomes::create(dim, std::move(keys), std::move(indices));
}

bool same_biomes(const Tag& data, const Tag& palette, const gameplay::BiomeField& source,
                 std::span<const std::uint8_t, 64> expected) {
    const auto count = palette.items().size();
    if (!count || count > 64 || palette.element() != TagType::string) return false;
    std::array<std::uint8_t, 64> local{};
    std::bitset<256> seen;
    const auto names = source.palette();
    for (std::size_t i = 0; i < count; ++i) {
        const auto found = std::ranges::find(names, palette.items()[i].text());
        if (found == names.end()) return false;
        const auto slot = static_cast<std::uint8_t>(found - names.begin());
        if (seen.test(slot)) return false;
        seen.set(slot);
        local[i] = slot;
    }
    if (count == 1) {
        return data.keys().size() == 1 &&
               std::ranges::all_of(expected, [&](auto slot) { return slot == local[0]; });
    }
    const auto* values = child(data, "data", TagType::long_array);
    const auto bits = std::bit_width(count - 1);
    const auto stride = std::size_t{64} / bits;
    const auto mask = (std::uint64_t{1} << bits) - 1;
    if (!values || data.keys().size() != 2 || values->array().size() != (63 + stride) / stride) return false;
    std::size_t position = 0;
    for (const auto word : values->array()) {
        auto remaining = static_cast<std::uint64_t>(word);
        for (std::size_t i = 0; i < stride && position < expected.size(); ++i) {
            const auto index = remaining & mask;
            if (index >= count || local[index] != expected[position++]) return false;
            remaining >>= bits;
        }
        if (remaining) return false;
    }
    return position == expected.size();
}

Tag biome_section(std::span<const std::string> source, std::span<const std::uint8_t, 64> cells) {
    auto data = Tag::compound();
    auto palette = Tag::list(TagType::string);
    std::array<std::uint8_t, 256> slots{};
    std::array<std::uint32_t, 64> indices{};
    std::uint8_t count{};
    for (std::size_t i = 0; i < cells.size(); ++i) {
        auto& slot = slots[cells[i]];
        if (!slot) {
            palette.push(Tag::string(source[cells[i]]));
            slot = ++count;
        }
        indices[i] = slot - 1;
    }
    data.set("palette", std::move(palette));
    if (count > 1) data.set("data", Tag::long_array(server::pack_entries(indices, std::bit_width(count - 1u))));
    return data;
}

// Check air sections and palette-only sections before the block reader
// skips sections without block states. Reject any unrepresentable edit.
std::expected<void, std::string> check_biomes(const Tag* sections, const contracts::WorldShape& shape,
                                              std::string_view biome, const gameplay::BiomeField::Handle& source,
                                              ChunkPos pos) {
    const auto cells = source ? source->column(pos) : gameplay::BiomeField::Cells{};
    const auto count = static_cast<std::size_t>(shape.sections());
    if (!sections || sections->element() != TagType::compound || sections->items().size() < count ||
        sections->items().size() > count + 2)
        return std::unexpected("incomplete or invalid fixed biome sections");
    const auto bottom = shape.min_y >> 4;
    std::vector<bool> seen(count + 2); // one extra light section at either end
    for (const auto& section : sections->items()) {
        const auto* y = child(section, "Y", TagType::byte_);
        if (!y || y->integer() < bottom - 1 || y->integer() > bottom + shape.sections())
            return std::unexpected("invalid fixed biome section height");
        const auto index = static_cast<std::size_t>(y->integer() - bottom + 1);
        if (seen[index]) return std::unexpected("duplicate fixed biome section height");
        seen[index] = true;
        if (index == 0 || index == count + 1) {
            if (section.keys().size() < 2) return std::unexpected("empty section outside the world height");
            for (const auto& key : section.keys()) {
                if (key == "Y") continue;
                const auto* light = child(section, key, TagType::byte_array);
                if ((key != "BlockLight" && key != "SkyLight") || !light || light->array().size() != 2048)
                    return std::unexpected("invalid light section outside the world height");
            }
            continue;
        }
        const auto* data = child(section, "biomes", TagType::compound);
        const auto* palette = data ? child(*data, "palette", TagType::list) : nullptr;
        if (source) {
            const auto expected = std::span(cells).subspan((index - 1) * 64).first<64>();
            if (!palette || !same_biomes(*data, *palette, *source, expected))
                return std::unexpected(std::format("section {} disagrees with the biome source", y->integer()));
            continue;
        }
        if (!palette || data->keys().size() != 1 || palette->element() != TagType::string ||
            palette->items().size() != 1 || palette->items().front().text() != biome)
            return std::unexpected(std::format("section {} does not have fixed biome {}", y->integer(), biome));
    }
    if (std::find(seen.begin() + 1, seen.end() - 1, false) != seen.end() - 1)
        return std::unexpected("missing fixed biome section");
    return {};
}

std::expected<void, std::string> check_forced_chunks(std::span<const ChunkPos> positions, const contracts::RuleLimits& limits) {
    std::optional<ChunkPos> previous;
    for (const auto pos : positions) {
        if (previous && *previous >= pos) return std::unexpected("duplicate or unordered forced chunks");
        previous = pos;
        // The two rings surrounding a level 31 ticket must fit as well.
        if (!gameplay::TicketSet{}.add({1, pos, 0, contracts::TicketType::forced, 31}, contracts::DimensionId::overworld, 0, limits))
            return std::unexpected(std::format("forced chunk [{}, {}] exceeds the ticket bounds", pos.x, pos.z));
    }
    return {};
}

// DataPacks.Enabled is a stack. Disabled packs and enabled features are
// sets, emitted here in the order observed on both supported releases.
using data::experiment_names;

Tag pack_list(std::string_view experiment, bool enabled, bool builtin_noise = false) {
    auto list = Tag::list(TagType::string);
    if (enabled) {
        list.push(Tag::string("vanilla"));
        // The name of an external pack may contain any character.
        if (experiment.starts_with("file/")) list.push(Tag::string(std::string(experiment)));
        else for (const auto name : data::split_experiments(experiment)) list.push(Tag::string(std::string(name)));
    } else if (builtin_noise || !experiment.empty()) {
        for (const auto name : experiment_names)
            if (!data::selects_experiment(experiment, name)) list.push(Tag::string(std::string(name)));
    }
    return list;
}

Tag feature_list(std::string_view experiment) {
    auto flags = Tag::list(TagType::string);
    for (const auto& flag : data::feature_flags(experiment)) flags.push(Tag::string(flag));
    return flags;
}

bool same_members(const Tag* actual, const Tag& expected) {
    return actual && actual->type() == TagType::list && actual->element() == TagType::string &&
           actual->items().size() == expected.items().size() &&
           std::ranges::is_permutation(actual->items(), expected.items());
}

std::expected<void, std::string> check_level_experiment(
    const Tag& level, const contracts::VersionBundle& bundle, const std::optional<ExperimentIdentity>& selected) {
    const auto* packs = level.find("DataPacks");
    const auto* flags = level.find("enabled_features");
    if (packs && packs->type() != TagType::compound) return std::unexpected("level.dat: invalid DataPacks");
    const auto* enabled = packs ? packs->find("Enabled") : nullptr;
    if (enabled && (enabled->type() != TagType::list || (!enabled->items().empty() && enabled->element() != TagType::string)))
        return std::unexpected("level.dat: invalid DataPacks.Enabled");

    if (!selected) {
        // Ordinary legacy and external pack lists do not enable an experiment.
        // Detect either source independently, even with block substitution.
        if (flags && !same_members(flags, feature_list({})))
            return std::unexpected("level.dat: unsupported or unselected enabled_features");
        if (enabled)
            for (const auto& pack : enabled->items())
                if (std::ranges::contains(experiment_names, std::string_view(pack.text())) ||
                    (pack.text().starts_with("minecraft:") &&
                     std::ranges::contains(experiment_names, std::string_view(pack.text()).substr(10))))
                    return std::unexpected("level.dat: a built-in experiment requires an explicit matching selection");
        return {};
    }

    const auto& name = selected->name;
    if (!child(level, "DataVersion", TagType::int_))
        return std::unexpected("level.dat: an experimental world requires an Int DataVersion");
    if (const auto* version = level.find("Version")) {
        const auto* id = child(*version, "Id", TagType::int_);
        if (!id || id->integer() != bundle.data_version || text(*version, "Name") != bundle.game_version)
            return std::unexpected("level.dat: Version conflicts with the selected experiment");
    }
    if (!enabled || packs->keys().size() != 2 || *enabled != pack_list(name, true))
        return std::unexpected("level.dat: DataPacks.Enabled conflicts with the selected experiment");
    if (!same_members(packs->find("Disabled"), pack_list(name, false)))
        return std::unexpected("level.dat: DataPacks.Disabled conflicts with the selected experiment");
    if (!same_members(flags, feature_list(name)))
        return std::unexpected("level.dat: enabled_features conflicts with the selected experiment");

    // Missing experimental rules inherit their defaults. Explicit values
    // must be legal even if the importer can substitute unrelated data.
    if (const auto* rules = level.find("GameRules")) {
        if (rules->type() != TagType::compound) return std::unexpected("level.dat: invalid experimental GameRules");
        for (const auto& rule : bundle.schema.game_rules) {
            if (!rule.experimental) continue;
            const auto* value = rules->find(rule.name);
            if (!value) continue;
            if (!gameplay::game_rule_enabled(rule, data::selects_experiment(name, "minecart_improvements")) || value->type() != TagType::string)
                return std::unexpected(std::format("level.dat: unsupported experimental game rule {}", rule.name));
            std::int32_t v{};
            const auto& raw = value->text();
            const auto [end, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), v);
            if (ec != std::errc{} || end != raw.data() + raw.size() ||
                !gameplay::check_game_rule(bundle, {std::string(rule.name), v}, true))
                return std::unexpected(std::format("level.dat: unsupported experimental game rule {}", rule.name));
        }
    }
    return {};
}

// The disk format includes both the selected entity and the weighted
// alternatives. A cage without a plan has the same single entry in both
// places. A payload with data that no candidate keeps is refused.
Tag spawner_tag(BlockPos pos, const contracts::PassiveSpawner& cage, const contracts::cage_plan::Record& plan,
                const contracts::VersionBundle& bundle, bool old_limits = false) {
    auto subject = Tag::compound();
    subject.set("id", Tag::string(std::string(gameplay::entity_kind_name(gameplay::spawner_kind(cage).value()))));
    auto data = Tag::compound();
    data.set("entity", std::move(subject));
    auto choice = Tag::compound();
    choice.set("data", data);
    choice.set("weight", Tag::int_(1));
    auto options = Tag::list(TagType::compound);
    options.push(std::move(choice));
    auto tag = Tag::compound();
    tag.set("id", Tag::string("minecraft:mob_spawner"));
    tag.set("x", Tag::int_(pos.x));
    tag.set("y", Tag::int_(pos.y));
    tag.set("z", Tag::int_(pos.z));
    tag.set("keepPacked", Tag::byte(0));
    if (bundle.protocol != 769) tag.set("components", Tag::compound());
    tag.set("Delay", Tag::short_(cage.delay));
    tag.set("MinSpawnDelay", Tag::short_(cage.min_delay));
    tag.set("MaxSpawnDelay", Tag::short_(cage.max_delay));
    tag.set("SpawnCount", Tag::short_(cage.count));
    tag.set("MaxNearbyEntities", Tag::short_(cage.nearby));
    tag.set("RequiredPlayerRange", Tag::short_(cage.activation_range));
    tag.set("SpawnRange", Tag::short_(cage.spawn_range));
    if (plan) {
        const auto protocol = old_limits ? 0 : bundle.protocol;
        data = spawner_candidate(plan->current, protocol);
        // NBT writes every empty list with the end type. Use the same
        // type when comparing the saved record on the next import.
        options = Tag::list(plan->potentials.empty() ? TagType::end : TagType::compound);
        for (const auto& row : plan->potentials) {
            auto entry = Tag::compound();
            entry.set("data", spawner_candidate(row.data, protocol));
            entry.set("weight", Tag::int_(static_cast<std::int32_t>(row.weight)));
            options.push(std::move(entry));
        }
    }
    if (!plan || plan->drawn()) tag.set("SpawnData", std::move(data));
    tag.set("SpawnPotentials", std::move(options));
    return tag;
}

std::optional<contracts::PassiveSpawner> read_spawner(const Tag& be, BlockPos pos, contracts::cage_plan::Record& plan,
                                                      const contracts::VersionBundle& bundle, bool mobs) {
    contracts::PassiveSpawner cage;
    if (!read_spawner_plan(be, cage, plan) || ((cage.extended() || plan) && !mobs)) return {};
    const auto field = [&](std::string_view key, std::int16_t& value) {
        const auto* tag = child(be, key, TagType::short_);
        if (!tag) return false;
        value = static_cast<std::int16_t>(tag->integer());
        return true;
    };
    if (!field("Delay", cage.delay) || !field("MinSpawnDelay", cage.min_delay) ||
        !field("MaxSpawnDelay", cage.max_delay) || !field("SpawnCount", cage.count) ||
        !field("MaxNearbyEntities", cage.nearby) || !field("RequiredPlayerRange", cage.activation_range) ||
        !field("SpawnRange", cage.spawn_range) || !cage.valid()) return {};
    const auto saved = nbt::canonical(be);
    if (saved != nbt::canonical(spawner_tag(pos, cage, plan, bundle)) &&
        (!plan || saved != nbt::canonical(spawner_tag(pos, cage, plan, bundle, true)))) return {};
    return cage;
}

bool end_actor_supported(const gameplay::Entity& e, const contracts::VersionBundle& bundle,
                       contracts::DimensionId dimension) {
    const auto& shape = bundle.shape(dimension);
    return bundle.rules && bundle.rules->id == contracts::portal_rules &&
           (bundle.protocol == 769 || bundle.protocol == 772) &&
           e.id.value && e.uuid != entity::Uuid{} && e.seeded && e.own_random <= gameplay::LevelRandom::mask &&
           contracts::within_border(e.position) && e.position.y >= shape.min_y - 131072.0 &&
           e.position.y < shape.min_y + shape.height + 4096.0 && gameplay::valid_velocity(e.velocity) &&
           e.fall_distance >= 0 && e.fall_distance <= shape.height + 135168.0 &&
           (bundle.protocol != 769 || static_cast<float>(e.fall_distance) == e.fall_distance) &&
           e.air == gameplay::damage::max_air && !e.returns && !e.frozen_ticks && !e.contact.present() &&
           !e.piston_tick && e.piston_push == contracts::Vec3{} && !gameplay::entity_payload_fault(e);
}

Tag end_actor_id(entity::Uuid id) {
    const auto [hi, lo] = id;
    return Tag::int_array({static_cast<std::int32_t>(hi >> 32), static_cast<std::int32_t>(hi),
                           static_cast<std::int32_t>(lo >> 32), static_cast<std::int32_t>(lo)});
}

// Whether an imported id becomes an entity that keeps its tags in the
// common header.
bool plain_tag_kind(std::string_view id) {
    if (id.ends_with("minecart") || std::ranges::find(gameplay::boat_types, id) != gameplay::boat_types.end() ||
        std::ranges::find(gameplay::chest_boat_types, id) != gameplay::chest_boat_types.end()) return true;
    for (std::uint8_t kind = 0; kind < gameplay::entity_kind_count; ++kind)
        if (const auto type = static_cast<gameplay::EntityKind>(kind); gameplay::entity_kind_name(type) == id)
            return !gameplay::Entity{type}.own_tag_slot();
    return false;
}

constexpr std::pair<std::string_view, gameplay::EntityExtras::Flag> extra_fields[]{
    {"Silent", gameplay::EntityExtras::silent}, {"Glowing", gameplay::EntityExtras::glowing},
    {"Invulnerable", gameplay::EntityExtras::invulnerable}, {"NoGravity", gameplay::EntityExtras::weightless}};

// The flags that the header keeps for a kind, by its name in a save.
std::uint8_t extra_flags(std::string_view id) {
    using gameplay::EntityExtras, gameplay::EntityKind;
    if (id.ends_with("minecart")) return EntityExtras::kept(EntityKind::minecart);
    if (id == "minecraft:spectral_arrow") return EntityExtras::kept(EntityKind::arrow);
    if (id.ends_with("potion")) return EntityExtras::kept(EntityKind::splash);
    for (std::uint8_t kind = 0; kind < gameplay::entity_kind_count; ++kind)
        if (const auto type = static_cast<EntityKind>(kind); EntityExtras::kept(type) && gameplay::entity_kind_name(type) == id)
            return EntityExtras::kept(type);
    return 0;
}

Tag end_actor_tag(const gameplay::Entity& e, const contracts::VersionBundle& bundle, std::string name,
                  float yaw, float pitch, bool invulnerable) {
    const auto vec = [](contracts::Vec3 v) {
        auto list = Tag::list(TagType::double_);
        for (const auto n : {v.x, v.y, v.z}) list.push(Tag::double_(n));
        return list;
    };
    auto record = Tag::compound();
    record.set("id", Tag::string(std::move(name)));
    record.set("UUID", end_actor_id(e.uuid));
    record.set("Pos", vec(e.position));
    record.set("Motion", vec(e.velocity));
    auto rotation = Tag::list(TagType::float_);
    rotation.push(Tag::float_(yaw));
    rotation.push(Tag::float_(pitch));
    record.set("Rotation", std::move(rotation));
    record.set("OnGround", Tag::boolean(e.on_ground));
    if (bundle.protocol == 769) record.set("FallDistance", Tag::float_(static_cast<float>(e.fall_distance)));
    else record.set("fall_distance", Tag::double_(e.fall_distance));
    record.set("Fire", Tag::short_(bundle.protocol == 769 && e.kind == gameplay::EntityKind::end_crystal ? -1 : 0));
    record.set("Air", Tag::short_(gameplay::damage::max_air));
    record.set("PortalCooldown", Tag::int_(0));
    record.set("Invulnerable", Tag::boolean(invulnerable));
    return record;
}

Tag crystal_tag(const gameplay::Entity& e, const contracts::VersionBundle& bundle) {
    const auto& gem = e.crystal();
    auto record = end_actor_tag(e, bundle, "minecraft:end_crystal", gem.yaw, gem.pitch, gem.invulnerable);
    record.set("ShowBottom", Tag::boolean(gem.bottom));
    if (gem.beam) record.set("beam_target", Tag::int_array({gem.beam->x, gem.beam->y, gem.beam->z}));
    return record;
}

bool read_crystal(const Tag& record, gameplay::Entity& e, contracts::EntityId local, ChunkPos column,
                  const contracts::VersionBundle& bundle, contracts::DimensionId dimension) {
    const auto pos = numbers(record, "Pos", 3);
    const auto motion = numbers(record, "Motion", 3);
    const auto* angles = record.find("Rotation");
    const auto rot = angles ? item_rotation(*angles) : std::nullopt;
    if (!pos || !motion || !rot) return false;
    e.set_kind(gameplay::EntityKind::end_crystal);
    e.assign_spawn_id(local);
    e.own_random = gameplay::LevelRandom(static_cast<std::int64_t>(local.value)).state();
    e.position = {pos->at(0), pos->at(1), pos->at(2)};
    e.velocity = {motion->at(0), motion->at(1), motion->at(2)};
    e.on_ground = integer(record, "OnGround") == 1;
    e.fall_distance = real(record, bundle.protocol == 769 ? "FallDistance" : "fall_distance").value_or(0);
    auto& gem = e.crystal();
    gem.yaw = rot->yaw;
    gem.pitch = rot->pitch;
    gem.bottom = integer(record, "ShowBottom") == 1;
    gem.invulnerable = integer(record, "Invulnerable") == 1;
    if (const auto* target = record.find("beam_target")) {
        if (target->type() != TagType::int_array || target->array().size() != 3) return false;
        const auto& a = target->array();
        gem.beam = BlockPos{static_cast<int>(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2])};
    }
    // A foreign field must not disappear silently on a cold resave.
    return end_actor_supported(e, bundle, dimension) && contracts::chunk_of(contracts::block_of(e.position)) == column &&
           nbt::canonical(record) == nbt::canonical(crystal_tag(e, bundle));
}

Tag dragon_tag(const gameplay::Entity& e, const contracts::VersionBundle& bundle) {
    const auto& d = e.dragon();
    auto record = end_actor_tag(e, bundle, "minecraft:ender_dragon", d.yaw, d.pitch, d.invulnerable);
    record.set("DragonPhase", Tag::int_(static_cast<int>(d.phase)));
    record.set("DragonDeathTime", Tag::int_(d.death_ticks));
    record.set("Health", Tag::float_(d.health));
    record.set("DeathTime", Tag::short_(0));
    record.set("HurtTime", Tag::short_(d.hurt_time));
    record.set("HurtByTimestamp", Tag::int_(d.hurt_stamp));
    record.set("AbsorptionAmount", Tag::float_(0.f));
    record.set("FallFlying", Tag::boolean(false));
    record.set("CanPickUpLoot", Tag::boolean(false));
    record.set("LeftHanded", Tag::boolean(d.left_handed));
    record.set("PersistenceRequired", Tag::boolean(d.persistent));
    if (d.no_ai) record.set("NoAI", Tag::boolean(true));
    if (d.silent) record.set("Silent", Tag::boolean(true));
    auto brain = Tag::compound();
    brain.set("memories", Tag::compound());
    record.set("Brain", std::move(brain));
    auto attributes = Tag::list(TagType::end);
    if (d.has_follow_bonus) {
        const auto key = Tag::string("minecraft:random_spawn_bonus");
        auto modifier = Tag::compound();
        modifier.set("id", key);
        modifier.set("amount", Tag::double_(d.follow_bonus));
        modifier.set("operation", Tag::string("add_multiplied_base"));
        auto modifiers = Tag::list(TagType::compound);
        modifiers.push(std::move(modifier));
        auto follow = Tag::compound();
        follow.set("id", Tag::string("minecraft:follow_range"));
        follow.set("base", Tag::double_(16.));
        follow.set("modifiers", std::move(modifiers));
        attributes.push(std::move(follow));
    }
    record.set("attributes", std::move(attributes));
    if (bundle.protocol == 769) {
        const auto equipment = [&](const char* items, const char* chances, int count) {
            auto slots = Tag::list(TagType::compound);
            auto rates = Tag::list(TagType::float_);
            for (int i = 0; i < count; ++i) {
                slots.push(Tag::compound());
                rates.push(Tag::float_(d.zero_drops ? 0.f : .085f));
            }
            record.set(items, std::move(slots));
            record.set(chances, std::move(rates));
        };
        equipment("HandItems", "HandDropChances", 2);
        equipment("ArmorItems", "ArmorDropChances", 4);
    } else {
        if (d.last_player != entity::Uuid{}) {
            record.set("last_hurt_by_player", end_actor_id(d.last_player));
            record.set("last_hurt_by_player_memory_time", Tag::int_(d.player_memory));
        }
        if (d.last_mob != entity::Uuid{}) {
            record.set("last_hurt_by_mob", end_actor_id(d.last_mob));
            record.set("ticks_since_last_hurt_by_mob", Tag::int_(d.mob_elapsed));
        }
    }
    return record;
}

bool read_dragon(const Tag& record, gameplay::Entity& e, contracts::EntityId local, ChunkPos column,
                 const contracts::VersionBundle& bundle, contracts::DimensionId dimension) {
    const auto pos = numbers(record, "Pos", 3);
    const auto motion = numbers(record, "Motion", 3);
    const auto* angles = record.find("Rotation");
    const auto rot = angles ? item_rotation(*angles) : std::nullopt;
    if (!pos || !motion || !rot) return false;
    e.set_kind(gameplay::EntityKind::ender_dragon);
    e.assign_spawn_id(local);
    e.position = {pos->at(0), pos->at(1), pos->at(2)};
    e.velocity = {motion->at(0), motion->at(1), motion->at(2)};
    e.on_ground = integer(record, "OnGround") == 1;
    e.fall_distance = real(record, bundle.protocol == 769 ? "FallDistance" : "fall_distance").value_or(0);
    auto& d = e.dragon();
    d.yaw = rot->yaw;
    d.pitch = rot->pitch;
    d.invulnerable = integer(record, "Invulnerable") == 1;
    d.no_ai = integer(record, "NoAI") == 1;
    d.silent = integer(record, "Silent") == 1;
    d.persistent = integer(record, "PersistenceRequired") == 1;
    d.left_handed = integer(record, "LeftHanded") == 1;
    d.phase = static_cast<gameplay::DragonPhase>(integer(record, "DragonPhase").value_or(10));
    d.death_ticks = static_cast<std::uint16_t>(integer(record, "DragonDeathTime").value_or(0));
    d.hurt_stamp = static_cast<std::int32_t>(integer(record, "HurtByTimestamp").value_or(0));
    d.hurt_time = static_cast<std::uint8_t>(integer(record, "HurtTime").value_or(0));
    if (const auto* hp = child(record, "Health", TagType::float_)) d.health = static_cast<float>(hp->real());
    if (bundle.protocol == 769) {
        const auto* drops = child(record, "HandDropChances", TagType::list);
        d.zero_drops = drops && !drops->items().empty() && drops->items().front().real() == 0;
    } else {
        d.last_player = source_uuid(record, "last_hurt_by_player").value_or(entity::Uuid{});
        d.last_mob = source_uuid(record, "last_hurt_by_mob").value_or(entity::Uuid{});
        d.player_memory = static_cast<std::uint8_t>(integer(record, "last_hurt_by_player_memory_time").value_or(0));
        d.mob_elapsed = static_cast<std::uint8_t>(integer(record, "ticks_since_last_hurt_by_mob").value_or(0));
    }
    if (const auto* attrs = child(record, "attributes", TagType::list); attrs && !attrs->items().empty()) {
        const auto* modifiers = child(attrs->items().front(), "modifiers", TagType::list);
        if (!modifiers || modifiers->items().size() != 1) return false;
        const auto bonus = real(modifiers->items().front(), "amount");
        if (!bonus) return false;
        d.has_follow_bonus = true;
        d.follow_bonus = *bonus;
    }
    // Equality after a complete encode also rejects unknown equipment,
    // memories, mistyped numerics, truncated counters and partial UUIDs.
    return end_actor_supported(e, bundle, dimension) && contracts::chunk_of(contracts::block_of(e.position)) == column &&
           nbt::canonical(record) == nbt::canonical(dragon_tag(e, bundle));
}

class Importer {
public:
    Importer(const contracts::VersionBundle& bundle, const ImportOptions& options,
             std::optional<ExperimentIdentity> experiment = {}, const WorldgenSource* external = nullptr)
        : bundle_(bundle), options_(options), content_(bundle, options.components), external_(external) {
        result_.report.experiment = std::move(experiment);
    }

    // One entity in its saved form, outside any world.
    std::expected<gameplay::Entity, std::string> actor(Tag saved, contracts::DimensionId level, std::uint64_t now, bool leave_raid) {
        const auto pos = numbers(saved, "Pos", 3);
        if (!pos) return std::unexpected("malformed entity position");
        const auto column = contracts::chunk_of(contracts::block_of({(*pos)[0], (*pos)[1], (*pos)[2]}));
        dimension_ = level;
        time_ = now;
        imported_.insert(column);
        result_.state.next_entity_id = 1;
        StoredChunk input{column, Tag::compound()};
        auto list = Tag::list(TagType::compound);
        list.push(std::move(saved));
        input.root.set("DataVersion", Tag::int_(bundle_.data_version));
        input.root.set("Entities", std::move(list));
        if (auto ok = read_entities(input); !ok) return std::unexpected(ok.error());
        if (!report().unsupported.empty()) return std::unexpected("unsupported " + report().unsupported.begin()->first);
        // A raider keeps the number of its raid for the rules. The record of a
        // witch has no place for it, so a witch of a structure leaves her raid.
        if (leave_raid) raiding_witches_.clear();
        if (entities_.size() != 1 || !passenger_links_.empty() || !raiding_witches_.empty())
            return std::unexpected("unsupported entity");
        return std::move(entities_.front());
    }

    // The contents of one block, outside any world.
    std::expected<BlockEntity, std::string> contents(Tag saved, BlockState state) {
        const BlockPos pos{};
        for (const auto* key : {"x", "y", "z"}) saved.set(key, Tag::int_(0));
        // Structure templates omit the chunk's packing flag. The cage
        // reader compares the full chunk record, including that flag.
        if (gameplay::is_passive_spawner(state) && !saved.find("keepPacked")) saved.set("keepPacked", Tag::byte(0));
        result_.state.level(dimension_).blocks.push_back({pos, state.raw()});
        if (auto ok = read_block_entity(contracts::chunk_of(pos), saved, "structure"); !ok) return std::unexpected(ok.error());
        if (!report().unsupported.empty()) return std::unexpected("unsupported " + report().unsupported.begin()->first);
        if (block_entities_.size() != 1) return std::unexpected("no block contents");
        return std::move(block_entities_.begin()->second);
    }

    std::expected<ImportResult, std::string> run(const fs::path& source) {
        if (options_.active_spawners() &&
            (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("configured spawner import requires v15 and a world namespace");
        if (options_.read_dimensions &&
            (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("dimension import requires v15 and a world namespace");
        if (options_.read_tick_targets && (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("precise scheduled targets require v15 and a world namespace");
        if (options_.entity_namespace == entity::Uuid{} ||
            (!options_.entity_namespace && !options_.reserved_players.empty()))
            return std::unexpected("missing world namespace for persistent entity import");
        if (!fs::is_directory(source)) return std::unexpected(std::format("{} is not a world directory", source.string()));
        if (in_use(source / "session.lock"))
            return std::unexpected(source.string() + " is open in another program; stop that server or game first");
        if (auto ok = check_folders(source, {}); !ok) return std::unexpected(ok.error());
        if (auto ok = read_level(source); !ok) return std::unexpected(ok.error());
        const bool storage_enabled = bundle_.rules && bundle_.rules->id == contracts::portal_rules;
        if (storage_enabled) {
            if (auto ok = one_file("data/scoreboard.dat", [&] { return read_scoreboard(source / "data" / "scoreboard.dat"); }); !ok)
                return std::unexpected(ok.error());
            auto saved = command_data::load(source / "data", bundle_.data_version, [](const fs::path& file) {
                const auto bytes = read_file(file, max_level_bytes);
                if (!bytes) return bytes;
                return inflate_any(*bytes, max_level_bytes, NbtFile::command_storage);
            }, [this](const std::string& file, const std::string& why) {
                const At at(*this, file);
                unsupported("command storage", 1, why);
            });
            if (!saved) return std::unexpected(saved.error());
            result_.state.command_storage = std::move(*saved);
            read_template_files(bundle_, source, result_.state.templates, report().notes);
        }
        for (const auto& key : options_.reserved_players) players_.insert({key.hi, key.lo});
        if (options_.players) {
            for (const auto& key : players::identities(source)) players_.insert({key.hi, key.lo});
            if (const auto& local = options_.players->local_player) players_.insert({local->hi, local->lo});
        }
        // Animal construction needs the same nonzero logical ID that
        // finish_level will assign to each accepted record.
        result_.state.next_entity_id = 1;
        if (auto ok = read_regions(source / "region", false); !ok) return std::unexpected(ok.error());
        if (auto ok = read_regions(source / "entities", true); !ok) return std::unexpected(ok.error());
        if (!options_.read_dimensions) {
            for (const auto& [dir, name] : {std::pair{"DIM-1", "the_nether"}, std::pair{"DIM1", "the_end"}})
                if (auto ok = check_dimension(source, dir, name); !ok) return std::unexpected(ok.error());
        }
        auto forced = read_forced_chunks(source, "data/chunks.dat");
        if (!forced) return std::unexpected(forced.error());
        report().forced_chunks = std::move(*forced);
        if (options_.players) {
            if (!options_.entity_namespace || !storage_enabled)
                return std::unexpected("player data requires v15 and a persistent world namespace");
            auto loaded = players::load(source, bundle_, *options_.players, player_items(content_), read_player, embedded_,
                [this](auto& player, const Tag& root) { return read_vehicle(player, root); }, &result_.state.raids,
                [this](const std::string& place, const std::string& kind, const std::string& why) {
                    const At at(*this, place);
                    if (kind.empty()) note(place + ": " + why);
                    else unsupported(kind, 1, why);
                });
            if (!loaded) return std::unexpected(loaded.error());
            if (!options_.read_dimensions && std::ranges::any_of(*loaded, [](const auto& p) {
                    return p.avatar->dimension != contracts::DimensionId::overworld;
                })) return std::unexpected("player outside the overworld requires dimension import");
            for (auto& player : *loaded)
                if (auto ok = settle_carried(player); !ok) return std::unexpected(ok.error());
            report().players = loaded->size();
            result_.state.players = std::move(*loaded);
        } else if (fs::exists(source / "playerdata") || fs::exists(source / "advancements") || fs::exists(source / "stats")) {
            note("player data is not imported");
        }
        if (const auto file = source / "data" / "random_sequences.dat"; fs::exists(file))
            if (auto ok = one_file("data/random_sequences.dat", [&] { return read_sequences(file); }); !ok) return std::unexpected(ok.error());
        if (storage_enabled)
            if (auto ok = one_file("data/raids.dat", [&] { return read_raids(source); }); !ok) return std::unexpected(ok.error());
        if (auto ok = read_maps(source / "data"); !ok) return std::unexpected(ok.error());
        if (fs::exists(source / "data"))
            note(storage_enabled ? "saved data other than forced chunks, random sequences, maps, raids, scoreboards and command storage is not imported" :
                 "saved data other than forced chunks, random sequences and maps (raids, scoreboards, world border) is not imported");
        note("light and heightmaps are not imported");
        if (auto done = finish_level(); !done) return std::unexpected(done.error());
        if (options_.read_dimensions) {
            if (auto ok = read_extra_level(source, "DIM-1", contracts::DimensionId::the_nether); !ok) return std::unexpected(ok.error());
            if (auto ok = read_extra_level(source, "DIM1", contracts::DimensionId::the_end); !ok) return std::unexpected(ok.error());
        }
        if (created_block_entities_ > 0) note(std::format("{} block entities were missing and were created empty", created_block_entities_));
        if (!report().unsupported.empty() && options_.unsupported == Unsupported::reject) {
            return std::unexpected("the world contains content Circuit does not support; nothing was imported. "
                                   "Import with the substitution policy to replace or drop it:" + losses_.summary());
        }
        report().losses = losses_.take();
        finish();
        if (options_.entity_namespace) {
            result_.state.entity_namespace = options_.entity_namespace;
            if (auto valid = entity::restore_occupied_uuids(result_.state, options_.reserved_players); !valid)
                return std::unexpected(valid.error());
        }
        return std::move(result_);
    }

private:
    ImportReport& report() { return result_.report; }
    void note(std::string text) { report().notes.push_back(std::move(text)); }
    // Where the record being read stands, for the list of losses.
    struct At {
        Importer& owner;
        std::string place, name;
        At(Importer& importer, std::string where, std::string subject = {})
            : owner(importer), place(std::exchange(importer.place_, std::move(where))),
              name(std::exchange(importer.name_, std::move(subject))) {}
        At(const At&) = delete;
        At& operator=(const At&) = delete;
        ~At() {
            owner.place_ = std::move(place);
            owner.name_ = std::move(name);
        }
    };
    std::string in_level(std::string_view what) const {
        return std::format("minecraft:{} {}", level_label(), what);
    }
    std::string column_place(ChunkPos pos) const { return in_level(std::format("chunk {} {}", pos.x, pos.z)); }
    std::string_view level_label() const {
        const auto name = contracts::dimension_name(dimension_);
        return name.starts_with("minecraft:") ? name.substr(10) : name;
    }
    void unsupported(const std::string& kind, std::size_t n = 1, const std::string& detail = {}) {
        if (trial_) {
            trial_->push_back({{}, kind, detail, {}, n});
            return;
        }
        report().unsupported[kind] += n;
        losses_.add({place_, kind, detail, name_, n});
    }
    // One file beside the terrain. The official servers start without what
    // such a file holds when they cannot read it.
    template <class Read>
    std::expected<void, std::string> one_file(const std::string& name, Read&& read) {
        const At at(*this, name);
        return spare(read(), "unreadable file");
    }
    // A limit of the whole import. No record is left out for it.
    std::unexpected<std::string> stop(std::string why) {
        stopped_ = true;
        return std::unexpected(std::move(why));
    }
    // A record that cannot be read costs itself and nothing else.
    std::expected<void, std::string> spare(std::expected<void, std::string> result, const std::string& kind) {
        if (result || stopped_) return result;
        unsupported(kind, 1, result.error());
        return {};
    }
    // One item of a container, without its unreadable parts.
    std::optional<contracts::ItemStack> read_item(const Tag& item) {
        auto exact = content_.stack(item);
        if (exact) return std::move(*exact);
        std::vector<std::string> lost;
        const auto rest = content_.repaired(item, false, lost);
        const At at(*this, place_, std::format("{}{}{}", text(item, "id").value_or("an item"),
                                               subject(item).empty() ? "" : " ", subject(item)));
        if (options_.unsupported == Unsupported::reject) {
            unsupported(exact.error());
            return {};
        }
        for (const auto& part : lost) unsupported(part);
        if (!rest) return {};
        auto stack = content_.stack(*rest);
        if (!stack) return {};
        return std::move(*stack);
    }

    // Only a folder that is absent holds nothing. A link without a target, a
    // file in its place or an unreadable one must not pass for an empty one.
    std::expected<void, std::string> check_folders(const fs::path& dir, const fs::path& relative) {
        try {
            for (const std::string_view area : {"region", "entities", "poi", "data", "playerdata", "advancements", "stats"}) {
                const auto path = dir / area;
                if (!fs::exists(fs::symlink_status(path))) continue;
                if (!fs::is_directory(path)) return std::unexpected("expected directory " + path.string());
                const bool regions = area == "region" || area == "entities" || area == "poi";
                for (const auto& file : fs::directory_iterator(path)) {
                    const auto name = file.path().filename().string();
                    if (regions) {
                        if (region_coords(name) && !file.is_regular_file())
                            return std::unexpected("expected region file " + file.path().string());
                    } else if (!file.exists()) {
                        const At at(*this, (relative / area / name).generic_string());
                        unsupported("unreadable file", 1, "a link without a target");
                    }
                }
            }
            return {};
        } catch (const fs::filesystem_error& e) {
            return std::unexpected(std::format("cannot inspect {}: {}", dir.string(), e.what()));
        }
    }

    // Region coordinates, scheduled job keys and container indices
    // are local to one dimension. UUIDs, the chunk budget and generated
    // entity IDs stay shared across the complete import.
    std::expected<void, std::string> read_extra_level(const fs::path& source, const fs::path& relative,
                                                       contracts::DimensionId dimension) {
        const auto dir = source / relative;
        try {
            if (!fs::exists(fs::symlink_status(dir))) return {};
            if (!fs::is_directory(dir)) return std::unexpected("expected dimension directory " + dir.string());
            if (auto ok = check_folders(dir, relative); !ok) return ok;
            auto forced = read_forced_chunks(source, relative / "data" / "chunks.dat");
            if (!forced) return std::unexpected(forced.error());
            for (auto pos : *forced) report().other_forced.push_back({dimension, pos});
            dimension_ = dimension;
            if (dimension == contracts::DimensionId::the_end && bundle_.rules && bundle_.rules->id == contracts::portal_rules)
                if (auto ok = one_file((relative / "data" / "raids_end.dat").generic_string(), [&] { return read_raids(dir); }); !ok) return ok;
            if (auto ok = read_regions(dir / "region", false); !ok) return ok;
            if (auto ok = read_regions(dir / "entities", true); !ok) return ok;
            const auto file = dir / "data" / "random_sequences.dat";
            if (fs::exists(file))
                if (auto ok = one_file((relative / "data" / "random_sequences.dat").generic_string(), [&] { return read_sequences(file); }); !ok) return ok;
            if (fs::is_directory(dir / "poi")) note(relative.string() + " point-of-interest caches are rebuilt from blocks");
            return finish_level();
        } catch (const fs::filesystem_error& e) {
            return std::unexpected(std::format("cannot inspect {}: {}", dir.string(), e.what()));
        }
    }

    std::expected<void, std::string> check_dimension(const fs::path& source, const fs::path& dir, std::string_view name) {
        const auto root = source / dir;
        try {
            if (!fs::exists(fs::symlink_status(root))) return {};
            if (!fs::is_directory(root)) return std::unexpected("expected dimension directory " + root.string());
            auto extra = read_forced_chunks(source, dir / "data" / "chunks.dat");
            if (!extra) return std::unexpected(extra.error());
            bool present = !extra->empty();
            // The End can have a saved raid clock before it has any terrain.
            if (name == "the_end" && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                fs::exists(root / "data" / "raids_end.dat")) present = true;
            // Other region files can exist without terrain. Inspect every candidate
            // even after finding data so a later I/O failure still reaches the caller.
            for (const auto* area : {"region", "entities", "poi"}) {
                const auto path = root / area;
                if (!fs::exists(fs::symlink_status(path))) continue;
                for (const auto& file : fs::directory_iterator(path)) {
                    if (!region_coords(file.path().filename().string())) continue;
                    if (!file.is_regular_file()) return std::unexpected("expected region file " + file.path().string());
                    if (file.file_size() != 0) present = true;
                }
            }
            if (present) unsupported(std::format("dimension minecraft:{}", name));
            return {};
        } catch (const fs::filesystem_error& e) {
            return std::unexpected(std::format("cannot inspect {}: {}", root.string(), e.what()));
        }
    }

    // Anvil stores logical scores, not the native holder table. Rebuild
    // lookup order once from the saved row order during import.
    std::expected<void, std::string> read_scoreboard(const fs::path& file) {
        if (!fs::exists(file)) return {};
        const auto fail = [](std::string why) { return std::unexpected("data/scoreboard.dat: " + why); };
        auto bytes = read_file(file, max_level_bytes);
        if (!bytes) return fail(bytes.error());
        auto raw = inflate_any(*bytes, max_level_bytes, NbtFile::scoreboard);
        if (!raw) return fail(raw.error());
        auto root = current(parse_nbt(*raw, max_level_bytes, NbtFile::scoreboard), file);
        if (!root) return fail(root.error());
        const auto* version = child(*root, "DataVersion", TagType::int_);
        const auto* data = child(*root, "data", TagType::compound);
        if (!data || !version || version->integer() != bundle_.data_version || root->keys().size() != 2)
            return fail("unsupported saved data header");
        score_data::Plain plain;
        auto loaded = score_data::read_board(*data, bundle_.protocol == 772, &plain);
        if (!loaded) return fail(loaded.error());
        for (const auto& words : plain) unsupported("text style", 1, "kept as the plain text \"" + words + "\"");
        result_.state.scores = std::move(*loaded);
        return {};
    }

    // The overworld's /forceload records in official 1.21.4 and 1.21.8 saves.
    // They can refer to columns which have no region data yet.
    std::expected<std::vector<ChunkPos>, std::string> read_forced_chunks(const fs::path& source, const fs::path& path) {
        const At at(*this, path.generic_string());
        auto positions = parse_forced_chunks(source, path);
        if (positions || stopped_) return positions;
        unsupported("forced chunks", 1, positions.error());
        return std::vector<ChunkPos>{};
    }
    std::expected<std::vector<ChunkPos>, std::string> parse_forced_chunks(const fs::path& source, const fs::path& path) {
        const auto file = source / path;
        std::vector<ChunkPos> positions;
        if (!fs::exists(file)) return positions;
        const auto fail = [&](std::string what) { return std::unexpected(path.string() + ": " + what); };
        auto data = read_file(file, max_level_bytes);
        if (!data) return std::unexpected(data.error());
        auto raw = inflate_any(*data, max_level_bytes, NbtFile::forced_chunks);
        if (!raw) return fail(raw.error());
        auto root = current(parse_nbt(*raw, max_level_bytes, NbtFile::forced_chunks), file);
        if (!root) return fail(root.error());
        const auto* version = child(*root, "DataVersion", TagType::int_);
        if (!version) return fail("missing or invalid DataVersion");
        if (version->integer() != bundle_.data_version) {
            unsupported(std::format("{} of DataVersion {}", path.string(), version->integer()));
            return positions;
        }
        const auto* saved = child(*root, "data", TagType::compound);
        if (!saved) return fail("missing or invalid data compound");
        const bool legacy = bundle_.data_version == 4189;
        if (saved->find(legacy ? "tickets" : "Forced")) return fail("ticket format conflicts with DataVersion");
        for (const auto& key : root->keys())
            if (key != "DataVersion" && key != "data") unsupported(std::format("{} field {}", path.string(), key));
        for (const auto& key : saved->keys())
            if (key != (legacy ? "Forced" : "tickets")) unsupported(std::format("{} data field {}", path.string(), key));

        if (legacy) {
            const auto* forced = child(*saved, "Forced", TagType::long_array);
            if (!forced) return fail("missing or invalid Forced array");
            if (forced->array().size() > options_.max_chunks) return stop(path.generic_string() + ": too many forced chunks");
            for (auto packed : forced->array()) {
                // The low half is X on disk, the opposite of the trace format.
                const auto bits = static_cast<std::uint64_t>(packed);
                positions.push_back({static_cast<std::int32_t>(bits), static_cast<std::int32_t>(bits >> 32)});
            }
        } else if (const auto* list = saved->find("tickets")) {
            // An empty 1.21.8 save omits the list.
            if (list->type() != TagType::list || (list->element() != TagType::compound && list->element() != TagType::end))
                return fail("invalid tickets list");
            if (list->items().size() > options_.max_chunks) return stop(path.generic_string() + ": too many tickets");
            for (const auto& entry : list->items()) {
                const auto* type = child(entry, "type", TagType::string);
                if (!type || type->text().empty()) return fail("missing or invalid ticket type");
                if (type->text() != "minecraft:forced") {
                    unsupported(std::format("{} ticket {}", path.string(), type->text()));
                    continue;
                }
                const auto* pos = child(entry, "chunk_pos", TagType::int_array);
                const auto* level = child(entry, "level", TagType::int_);
                if (!pos || pos->array().size() != 2 || !level) return fail("invalid forced ticket position or level");
                if (level->integer() != 31) {
                    unsupported(std::format("{} forced ticket level {}", path.string(), level->integer()));
                    continue;
                }
                if (entry.keys().size() != 3) {
                    unsupported(std::format("{} forced ticket with additional fields", path.string()));
                    continue;
                }
                positions.push_back({static_cast<std::int32_t>(pos->array()[0]), static_cast<std::int32_t>(pos->array()[1])});
            }
        }
        std::ranges::sort(positions);
        if (auto valid = check_forced_chunks(positions, bundle_.limits); !valid) return fail(valid.error());
        return positions;
    }

    // The overworld's random sequences of loot tables and the world's settings
    // for new ones (minecraft.wiki "Random sequence"). The 1.21.8 writer
    // omits true flags, while 1.21.4 writes them explicitly.
    std::expected<void, std::string> read_raids(const fs::path& path) {
        const auto end = dimension_ == contracts::DimensionId::the_end;
        const auto file = path / "data" / (end ? "raids_end.dat" : "raids.dat");
        if (!fs::exists(file)) return {};
        if (!options_.entity_namespace) {
            note("raid data requires persistent entity identities");
            return {};
        }
        auto data = read_file(file, max_level_bytes);
        if (!data) return std::unexpected(data.error());
        auto raw = inflate_any(*data, max_level_bytes, NbtFile::raids);
        if (!raw) return std::unexpected("invalid compressed raid data: " + raw.error());
        auto root = current(parse_nbt(*raw, max_level_bytes, NbtFile::raids), file);
        if (!root) return std::unexpected("invalid raid data: " + root.error());
        if (integer(*root, "DataVersion") != bundle_.data_version) {
            unsupported("raid data from another release");
            return {};
        }
        const auto* fields = child(*root, "data", TagType::compound);
        if (!fields) return std::unexpected("missing raid data");
        auto level = raid_data::read(*fields, bundle_.protocol == 772);
        if (!level) return std::unexpected("invalid saved raid");
        result_.state.raids.levels[end] = std::move(*level);
        return {};
    }

    bool link_raiders(gameplay::LevelDump& l) {
        if (dimension_ == contracts::DimensionId::the_nether) return true;
        auto& raids = result_.state.raids.levels[dimension_ == contracts::DimensionId::the_end];
        for (auto& body : l.entities) {
            std::int32_t id{}, wave{};
            if (gameplay::raider(body.kind)) {
                const auto& profile = std::get<contracts::RaiderData>(body.mob().equipped().profile.data);
                id = profile.raid;
                wave = profile.wave;
            } else if (body.kind == gameplay::EntityKind::witch) {
                const auto found = raiding_witches_.find(body.uuid);
                if (found != raiding_witches_.end()) std::tie(id, wave) = found->second;
            }
            if (!id) continue;
            const auto r = std::ranges::find(raids.events, id, &gameplay::Raid::id);
            if (r == raids.events.end()) {
                if (gameplay::raider(body.kind)) {
                    auto& profile = std::get<contracts::RaiderData>(body.mob().edit_equipped().profile.data);
                    profile.raid = profile.wave = 0;
                }
                note("cleared a raider membership whose raid is absent");
                continue;
            }
            if (wave <= 0 || wave > r->groups || r->members.size() >= 65535) return false;
            r->members.push_back({{body.uuid.high, body.uuid.low}, body.mob().health, std::uint8_t(wave)});
        }
        raiding_witches_.clear();
        return result_.state.raids.valid();
    }

    std::expected<void, std::string> read_sequences(const fs::path& file) {
        const auto fail = [](std::string what) { return std::unexpected("data/random_sequences.dat: " + what); };
        auto data = read_file(file, max_level_bytes);
        if (!data) return std::unexpected(data.error());
        auto raw = inflate_any(*data, max_level_bytes, NbtFile::random_sequences);
        if (!raw) return fail(raw.error());
        auto root = current(parse_nbt(*raw, max_level_bytes, NbtFile::random_sequences), file);
        if (!root) return fail(root.error());
        const auto version = integer(*root, "DataVersion");
        if (!version || !std::in_range<std::int32_t>(*version)) return fail("missing or invalid DataVersion");
        if (*version != bundle_.data_version) {
            unsupported(std::format("random sequences of DataVersion {}", *version));
            return {};
        }
        const auto* d = child(*root, "data", TagType::compound);
        if (!d) return fail("no data compound");
        // Preserve the integer widths accepted by earlier imports, but apply
        // defaults only to missing fields and never narrow a saved value.
        const auto setting = [&](std::string_view key, std::int64_t fallback) -> std::optional<std::int64_t> {
            const auto* t = d->find(key);
            if (!t) return fallback;
            if (!is_integral(t->type())) return std::nullopt;
            return t->integer();
        };
        const auto salt = setting("salt", 0);
        const auto world = setting("include_world_seed", 1);
        const auto name = setting("include_sequence_id", 1);
        if (!salt || !std::in_range<std::int32_t>(*salt)) return fail("invalid salt");
        if (world != 0 && world != 1) return fail("invalid include_world_seed");
        if (name != 0 && name != 1) return fail("invalid include_sequence_id");
        std::map<std::string, gameplay::RandomSequence> sequences;
        if (const auto* list = d->find("sequences")) {
            if (list->type() != TagType::compound) return fail("invalid sequences compound");
            for (std::size_t i = 0; i < list->keys().size(); ++i) {
                const auto& key = list->keys()[i];
                const auto id = key.contains(':') ? key : "minecraft:" + key;
                // An explicitly written namespace must be nonempty here.
                if (key.starts_with(':') || !protocol::valid_identifier(id))
                    return fail(std::format("invalid sequence id \"{}\"", key));
                const auto* source = list->items()[i].type() == TagType::compound
                                         ? child(list->items()[i], "source", TagType::long_array) : nullptr;
                if (!source || source->array().size() != 2) return fail(std::format("sequence {} has no 128-bit source", key));
                const auto& words = source->array();
                if (words[0] == 0 && words[1] == 0) return fail(std::format("sequence {} has an all-zero source", key));
                const gameplay::RandomSequence value{static_cast<std::uint64_t>(words[0]), static_cast<std::uint64_t>(words[1])};
                const auto [it, inserted] = sequences.emplace(id, value);
                if (!inserted && it->second != value) {
                    unsupported(std::format("conflicting aliases for random sequence {}", id));
                    it->second = value; // Explicit substitution retains the historical last value.
                }
            }
        }
        const decltype(result_.state.sequence_settings) settings{static_cast<std::int32_t>(*salt), *world != 0, *name != 0};
        if (have_sequence_settings_ && result_.state.sequence_settings != settings)
            return fail("different random sequence settings across dimensions");
        result_.state.sequence_settings = settings;
        have_sequence_settings_ = true;
        auto& level = result_.state.level(dimension_).sequences;
        level.assign(sequences.begin(), sequences.end());
        return {};
    }

    // The maps (data/map_<id>.dat) and the last map id given (idcounts.dat),
    // as both official servers save them: fields at their defaults (scale 0,
    // unlocked, tracking, not unlimited) can be absent. Decode attachment
    // positions as signed arrays and names with the version's text codec.
    std::expected<void, std::string> read_maps(const fs::path& dir) {
        const auto root_of = [&](const fs::path& file) -> std::expected<std::optional<Tag>, std::string> {
            auto data = read_file(file, max_level_bytes);
            if (!data) return std::unexpected(data.error());
            auto raw = inflate_any(*data, max_level_bytes, NbtFile::map);
            if (!raw) return std::unexpected(raw.error());
            auto root = current(parse_nbt(*raw, max_level_bytes, NbtFile::map), file);
            if (!root) return std::unexpected(root.error());
            const auto version = integer(*root, "DataVersion");
            if (version != bundle_.data_version) {
                unsupported(std::format("saved data of DataVersion {}", version ? std::to_string(*version) : "none"));
                return std::optional<Tag>{};
            }
            return std::optional<Tag>{std::move(*root)};
        };
        std::error_code ec;
        const auto counter = [&](const fs::path& file) -> std::expected<void, std::string> {
            auto root = root_of(file);
            if (!root) return std::unexpected(root.error());
            if (!*root) return {};
            const auto* d = child(**root, "data", TagType::compound);
            if (!d) return std::unexpected("no data compound");
            if (!d->find("map")) return {};
            const auto last = integer(*d, "map");
            if (!last || *last < -1 || *last > INT32_MAX) return std::unexpected("invalid map id");
            result_.state.last_map_id = static_cast<std::int32_t>(*last);
            return {};
        };
        if (const auto file = dir / "idcounts.dat"; fs::exists(file))
            if (auto ok = one_file("data/idcounts.dat", [&] { return counter(file); }); !ok) return ok;
        const auto one = [&](const fs::path& path) -> std::expected<void, std::string> {
            const auto name = path.filename().string();
            const auto digits = file_stem(name, "map_", ".dat");
            if (!digits || digits->size() > 10 || (digits->size() > 1 && digits->starts_with('0'))) return {};
            // Parse all ten digits before distinguishing an unrelated file from an out-of-range map id.
            std::uint64_t id{};
            const auto end = digits->data() + digits->size();
            const auto parsed = std::from_chars(digits->data(), end, id);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
            const auto fail = [](std::string what) { return std::unexpected(std::move(what)); };
            if (id > INT32_MAX) return fail("invalid map id");
            auto root = root_of(path);
            if (!root) return fail(root.error());
            if (!*root) return {};
            const auto* d = child(**root, "data", TagType::compound);
            if (!d) return fail("no data compound");
            gameplay::MapData map;
            map.id = static_cast<std::int32_t>(id);
            const auto x = integer(*d, "xCenter"), z = integer(*d, "zCenter");
            if (!x || !z || *x < INT32_MIN || *x > INT32_MAX || *z < INT32_MIN || *z > INT32_MAX) return fail("no center");
            map.x_center = static_cast<std::int32_t>(*x);
            map.z_center = static_cast<std::int32_t>(*z);
            // Defaults apply to absent fields. A damaged value must not
            // silently change a map's scale, tracking or pixels.
            for (const auto* key : {"scale", "locked", "trackingPosition", "unlimitedTracking"})
                if (d->find(key) && !integer(*d, key)) return fail(std::format("invalid {}", key));
            const auto scale = integer(*d, "scale").value_or(0);
            if (scale < 0 || scale > gameplay::max_map_scale) return fail("invalid scale");
            map.scale = static_cast<std::uint8_t>(scale);
            const auto dimension = text(*d, "dimension");
            const auto level = dimension ? contracts::dimension_by_name(*dimension) : std::nullopt;
            if (!level) {
                unsupported(std::format("maps of dimension {}", dimension.value_or("none")));
                return {};
            }
            map.dimension = *level;
            map.locked = integer(*d, "locked").value_or(0) != 0;
            map.tracking_position = integer(*d, "trackingPosition").value_or(1) != 0;
            map.unlimited_tracking = integer(*d, "unlimitedTracking").value_or(0) != 0;
            if (const auto* colors = d->find("colors")) {
                if (colors->type() != TagType::byte_array) return fail("invalid colors");
                if (colors->array().size() != gameplay::map_pixels) return fail("colors are not 128 by 128");
                for (std::size_t k = 0; k < gameplay::map_pixels; ++k) map.colors[k] = static_cast<std::uint8_t>(colors->array()[k]);
            }
            for (const std::string_view key : {"banners", "frames"}) {
                const auto* list = d->find(key);
                if (!list) continue;
                if (list->type() != TagType::list || list->items().size() > gameplay::map_marker_limit)
                    return fail("invalid map attachments");
                for (const auto& attachment : list->items()) {
                    const auto* pos = child(attachment, "pos", TagType::int_array);
                    if (!pos || pos->array().size() != 3) return fail("invalid map attachment position");
                    const BlockPos point{static_cast<std::int32_t>(pos->array()[0]),
                                         static_cast<std::int32_t>(pos->array()[1]),
                                         static_cast<std::int32_t>(pos->array()[2])};
                    if (key == "banners") {
                        // Both releases omit the dye of the white banner at 31 -60 92.
                        const auto color = gameplay::banner_dye(attachment.find("color") ?
                            text(attachment, "color").value_or("") : "white");
                        if (!color) return fail("invalid map banner color");
                        gameplay::MapBanner pin{point, *color};
                        if (const auto* name = attachment.find("name")) {
                            auto encoded = content_.custom_name(*name);
                            if (!encoded || encoded->value.size() > gameplay::map_name_limit)
                                return fail("invalid map banner name");
                            pin.label = contracts::Blob(std::move(encoded->value));
                        }
                        map.banners.push_back(std::move(pin));
                    } else {
                        const auto angle = integer(attachment, "rotation");
                        const auto index = integer(attachment, "entity_id");
                        if (!angle || !index || *angle < -360 || *angle > 360 || *index < INT32_MIN || *index > INT32_MAX)
                            return fail("invalid map frame");
                        map.frames.push_back({point, static_cast<std::int32_t>(*angle), static_cast<std::int32_t>(*index)});
                    }
                }
            }
            if (!map.valid_markers()) return fail("invalid or duplicate map markers");
            result_.state.last_map_id = std::max(result_.state.last_map_id, map.id);
            result_.state.maps.push_back(std::move(map));
            return {};
        };
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_regular_file())
                if (auto ok = one_file("data/" + e.path().filename().string(), [&] { return one(e.path()); }); !ok) return ok;
        std::ranges::sort(result_.state.maps, {}, &gameplay::MapData::id);
        return {};
    }

    static std::expected<Tag, std::string> open_level(const fs::path& file) {
        auto data = read_file(file, max_level_bytes);
        if (!data) return std::unexpected(data.error());
        // A repeated key must not hide an active experiment on the default path.
        const auto mode = NbtFile::level;
        const auto name = file.filename().string();
        auto raw = inflate_any(*data, max_level_bytes, mode);
        if (!raw) return std::unexpected(name + ": " + raw.error());
        auto root = parse_nbt(*raw, max_level_bytes, mode);
        if (!root) return std::unexpected(name + ": " + root.error());
        if (!child(*root, "Data", TagType::compound)) return std::unexpected(name + " has no Data compound");
        return std::move(*root);
    }
    // What level.dat holds of features Circuit does not have yet.
    void name_level_losses(const Tag& level) {
        if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules) name_old_level_losses(level);
        if (integer(level, "DifficultyLocked").value_or(0)) unsupported("locked difficulty");
        if (external_ || report().experiment) return;
        const auto* packs = child(level, "DataPacks", TagType::compound);
        if (const auto* enabled = packs ? child(*packs, "Enabled", TagType::list) : nullptr)
            for (const auto& pack : enabled->items())
                // The pack itself is a choice of the server, which may well have it.
                if (pack.type() == TagType::string && pack.text() != "vanilla")
                    note("the world selects the data pack " + pack.text() + "; select it in the server configuration too");
    }

    // The border and the hardcore flag, which only v15 worlds keep.
    void name_old_level_losses(const Tag& level) {
        constexpr std::pair<std::string_view, double> border[]{
            {"BorderCenterX", 0}, {"BorderCenterZ", 0}, {"BorderSize", 59999968}, {"BorderSizeLerpTarget", 59999968},
            {"BorderSizeLerpTime", 0}, {"BorderSafeZone", 5}, {"BorderDamagePerBlock", .2}, {"BorderWarningBlocks", 5},
            {"BorderWarningTime", 15}};
        std::string changed;
        for (const auto& [key, usual] : border) {
            const auto* field = level.find(key);
            if (!field) continue;
            const double value = is_integral(field->type()) ? static_cast<double>(field->integer()) : field->real();
            if (value != usual) changed += std::format("{}{} {}", changed.empty() ? "" : ", ", key, value);
        }
        if (!changed.empty()) unsupported("world border", 1, changed);
        if (integer(level, "hardcore").value_or(0)) unsupported("hardcore mode");
    }

    // A record under data, in the form of the selected release.
    std::expected<Tag, std::string> current(std::expected<Tag, std::string> root, const fs::path& file) {
        if (root && upgrade::known(integer(*root, "DataVersion").value_or(0), bundle_.data_version)) {
            *root = upgrade::raise(*root, upgrade::Record::saved_data, file.stem().string());
            ++upgraded_;
        }
        return root;
    }

    std::expected<void, std::string> read_level(const fs::path& source) {
        const At at(*this, "level.dat");
        const auto file = source / "level.dat";
        auto root = open_level(file);
        if (!root) {
            // The official servers turn to the copy of the save before.
            const auto why = root.error();
            root = open_level(source / "level.dat_old");
            if (!root) return std::unexpected(why);
            unsupported("newest level.dat", 1, why + "; level.dat_old was read");
        }
        if (upgrade::known(integer(*child(*root, "Data", TagType::compound), "DataVersion").value_or(0), bundle_.data_version)) {
            *root = upgrade::raise(*root, upgrade::Record::level);
            ++upgraded_;
        }
        const auto* level = child(*root, "Data", TagType::compound);
        if (options_.players) {
            if (const auto* local = level->find("Player")) {
                if (local->type() != TagType::compound) unsupported("local player", 1, "Data.Player is not a compound");
                else if (!options_.players->local_player)
                    unsupported("local player", 1, "Data.Player requires an explicit local player UUID");
                else {
                    // A wrong --local-player is a mapping error even when
                    // unsupported records may be left out of the import.
                    const auto key = *options_.players->local_player;
                    if (local->find("UUID") && source_uuid(*local) != entity::Uuid{key.hi, key.lo})
                        return std::unexpected("Data.Player UUID differs from the local player");
                    embedded_ = *local;
                }
            }
        }
        const auto version = integer(*level, "DataVersion");
        if (version != bundle_.data_version)
            return std::unexpected(std::format("the world has DataVersion {}; expected {} (Java Edition {})",
                                               version ? std::to_string(*version) : "none", bundle_.data_version, bundle_.game_version));
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules)
            if (const auto* bars = level->find("CustomBossEvents")) {
                score_data::Plain plain;
                auto saved = score_data::read_bars(*bars, bundle_.protocol == 772, &plain);
                if (saved) result_.state.bossbars = std::move(*saved);
                else unsupported("boss bars", 1, saved.error());
                for (const auto& words : saved ? plain : score_data::Plain{})
                    unsupported("text style", 1, "boss bar kept as the plain text \"" + words + "\"");
            }
        if (auto ok = check_level_experiment(*level, bundle_, report().experiment); !ok) return ok;
        name_level_losses(*level);
        report().level_name = text(*level, "LevelName").value_or("");
        const auto time = integer(*level, "Time").value_or(0);
        if (time < 0) return std::unexpected("level.dat: negative time");
        time_ = static_cast<std::uint64_t>(time);
        report().time = time_;
        auto day = integer(*level, "DayTime").value_or(0);
        if (day < 0) {
            unsupported("negative day time", 1, std::to_string(day) + "; read as 0");
            day = 0;
        }
        result_.state.day_time = day;
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules)
            if (const auto* events = level->find("ScheduledEvents")) {
                auto pending = read_schedule(*events);
                if (pending) result_.state.schedule = std::move(*pending);
                else unsupported("scheduled functions", 1, pending.error());
            }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            auto& timer = result_.state.traders;
            if (const auto* delay = level->find("WanderingTraderSpawnDelay")) {
                if (delay->type() != TagType::int_ || delay->integer() < 0)
                    unsupported("wandering trader delay");
                else timer.delay = static_cast<std::int32_t>(delay->integer());
            }
            if (const auto* chance = level->find("WanderingTraderSpawnChance")) {
                if (chance->type() != TagType::int_ || chance->integer() < 0 || chance->integer() > 100)
                    unsupported("wandering trader chance");
                else timer.chance = static_cast<std::uint8_t>(chance->integer());
            }
            if (!timer.delay && !timer.chance) timer = {};
            if (level->find("WanderingTraderId")) {
                const auto id = source_uuid(*level,"WanderingTraderId");
                if (!id || *id == entity::Uuid{}) unsupported("wandering trader identity");
                else timer.last = *id;
            }
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            if (const auto* mode = level->find("GameType")) {
                if (mode->type() != TagType::int_ || mode->integer() < 0 || mode->integer() > 3)
                    unsupported("default game mode");
                else result_.state.default_game_mode = static_cast<std::uint8_t>(mode->integer());
            }
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules)
            result_.state.host_rules.hardcore = integer(*level, "hardcore").value_or(0) != 0;
        // Normal when the file does not say.
        auto difficulty = integer(*level, "Difficulty").value_or(2);
        if (difficulty < 0 || difficulty > contracts::max_difficulty) {
            unsupported("difficulty", 1, std::to_string(difficulty) + "; read as normal");
            difficulty = 2;
        }
        result_.state.difficulty = result_.state.host_rules.hardcore ? contracts::max_difficulty : static_cast<std::uint8_t>(difficulty);
        // The weather's flags and timers; its levels follow the flags, as when
        // the official servers load a world.
        auto& weather = result_.state.weather;
        const auto timer = [&](std::string_view key, std::int32_t& out) {
            const auto v = integer(*level, key).value_or(0);
            if (v < 0 || v > INT32_MAX) return false;
            out = static_cast<std::int32_t>(v);
            return true;
        };
        if (!timer("clearWeatherTime", weather.clear_time) || !timer("rainTime", weather.rain_time) || !timer("thunderTime", weather.thunder_time))
            unsupported("weather time");
        weather.raining = integer(*level, "raining").value_or(0) != 0;
        weather.thundering = integer(*level, "thundering").value_or(0) != 0;
        gameplay::restart_weather(weather);
        // Game rules are strings; the state keeps those away from their defaults.
        if (const auto* rules = child(*level, "GameRules", TagType::compound)) {
            std::size_t ignored = 0;
            std::string ignored_names;
            for (std::size_t i = 0; i < rules->keys().size(); ++i) {
                const auto& name = rules->keys()[i];
                const auto* rule = bundle_.schema.game_rule(name);
                const bool minecarts = report().experiment && data::selects_experiment(report().experiment->name, "minecart_improvements");
                if (!rule || !gameplay::game_rule_enabled(*rule, minecarts) || rules->items()[i].type() != TagType::string) {
                    ++ignored;
                    ignored_names += (ignored_names.empty() ? "" : ", ") + name;
                    continue;
                }
                const auto& value = rules->items()[i].text();
                std::int32_t v{};
                bool valid = true;
                if (rule->type == contracts::GameRuleType::boolean) {
                    valid = value == "true" || value == "false";
                    v = value == "true" ? 1 : 0;
                } else {
                    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
                    valid = ec == std::errc{} && end == value.data() + value.size();
                }
                if (const auto limit = gameplay::rule_work_limit(name); valid && v > limit) {
                    note(std::format("Circuit limits {} to {} (level.dat has {})", name, limit, v));
                    v = limit;
                }
                if (!valid || !gameplay::check_game_rule(bundle_, {name, v}, minecarts)) {
                    unsupported("game rule " + name, 1, std::format("the invalid value {}; read as the default", value));
                    continue;
                }
                if (v != rule->default_value) result_.state.game_rules[name] = v;
            }
            if (ignored > 0) note(std::format("{} game rules the version does not have were ignored: {}", ignored, ignored_names));
        }
        const auto* gen = child(*level, "WorldGenSettings", TagType::compound);
        if (options_.read_structure_settings) {
            if (bundle_.rules->id != contracts::portal_rules)
                return std::unexpected("level.dat: structure settings require v15");
            if (gen) {
                if (auto ok = read_structure_settings(*gen, report().structures); !ok) return ok;
                if (report().structures.customized() && !gen->find("dimensions"))
                    return std::unexpected("level.dat: structure settings require a generator");
            }
        }
        if (gen && gen->find("bonus_chest") && bundle_.rules->id == contracts::portal_rules) {
            const auto* flag = child(*gen, "bonus_chest", TagType::byte_);
            if (!flag || (flag->integer() != 0 && flag->integer() != 1))
                return std::unexpected("level.dat: invalid bonus chest flag");
            report().bonus_chest = flag->integer() != 0;
        }
        if (external_) {
            const auto* packs = child(*level, "DataPacks", TagType::compound);
            const auto entry = external_->entry();
            const auto* enabled = packs ? child(*packs, "Enabled", TagType::list) : nullptr;
            if (!enabled || packs->keys().size() != 2 || *enabled != pack_list(entry, true) ||
                !same_members(packs->find("Disabled"), pack_list(entry, false, external_->vanilla())))
                return std::unexpected("level.dat: different worldgen pack selection");
            const auto* seed = gen ? child(*gen, "seed", TagType::long_) : nullptr;
            if (!seed) return std::unexpected("level.dat: missing world generator seed");
            if (external_->vanilla()) {
                const auto* structures = child(*gen, "generate_features", TagType::byte_);
                if (!structures || structures->integer() != report().structures.generate)
                    return std::unexpected("level.dat: built-in terrain requires matching structure settings");
            }
            report().seed = static_cast<std::uint64_t>(seed->integer());
            if (!external_->matches_generator(report().seed, *gen, report().bonus_chest, report().structures))
                return std::unexpected("level.dat: different or unsupported world generator");
            if (!child(*level, "SpawnX", TagType::int_) || !child(*level, "SpawnY", TagType::int_) ||
                !child(*level, "SpawnZ", TagType::int_))
                return std::unexpected("level.dat: missing external world spawn");
            if (auto valid = external_->check_pack(bundle_, file.parent_path()); !valid) return valid;
            auto source = external_->biomes(bundle_, report().seed);
            if (!source) return std::unexpected(source.error());
            biomes_ = std::move(*source);
            report().flat_layers = external_->layers();
            if (external_->flat_structures()) {
                if (!options_.read_structure_settings || !known_biome(bundle_, external_->flat_biome()))
                    return std::unexpected("structure pack needs a supported flat biome and structure settings");
                report().flat_biome = external_->flat_biome();
            }
            note(external_->vanilla() ? "preserved built-in generator " + external_->label() :
                                       "preserved custom generator with " + entry);
        } else if (gen) {
            report().seed = static_cast<std::uint64_t>(integer(*gen, "seed").value_or(0));
            if (const auto* dimensions = child(*gen, "dimensions", TagType::compound); dimensions && options_.read_flat_biome) {
                const auto* world = child(*dimensions, "minecraft:overworld", TagType::compound);
                const auto* source = world ? child(*world, "generator", TagType::compound) : nullptr;
                const auto* settings = source ? child(*source, "settings", TagType::compound) : nullptr;
                const auto* features = settings ? child(*settings, "features", TagType::byte_) : nullptr;
                const auto* packs = child(*level, "DataPacks", TagType::compound);
                const auto* enabled = packs ? child(*packs, "Enabled", TagType::list) : nullptr;
                if (features && features->integer() && enabled && std::ranges::any_of(enabled->items(), [](const Tag& pack) {
                        return pack.type() == TagType::string && pack.text().starts_with("file/");
                    }))
                    return std::unexpected("level.dat: decorated terrain needs its explicit generator and data pack");
                if (source && text(*source, "type") == "minecraft:noise") {
                    const auto name = text(*source, "settings").value_or("");
                    if (density_preset_name(name))
                        return std::unexpected("level.dat: a named noise generator needs its preset and data pack");
                    if (bundle_.rules->id == contracts::portal_rules && options_.read_dimensions &&
                        (name == "minecraft:overworld" || name == "minecraft:large_biomes" || name == "minecraft:amplified"))
                        return std::unexpected("level.dat: select the corresponding built-in level-type, jar and biome reports");
                }
            }
            if (gen->find("dimensions")) {
                if (auto ok = read_flat_layers(*gen, bundle_, options_, report()); !ok) return ok;
                if (report().structures.customized() && report().flat_layers.empty() && !report().void_preset)
                    return std::unexpected("level.dat: unsupported generator with structure settings");
                if (report().bonus_chest && options_.read_flat_biome && report().flat_layers.empty() && !report().void_preset)
                    return std::unexpected("level.dat: unsupported generator with a bonus chest");
                if (report().flat_layers.empty() && !report().void_preset)
                    note(options_.read_flat_biome
                        ? "overworld generator settings were omitted because they do not describe supported feature-free flat layers"
                        : "overworld generator settings were omitted because they do not describe supported feature-free plains layers");
            }
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            if (const auto* dragon = level->find("DragonFight")) {
                auto fight = read_end_fight(*dragon, report().seed);
                if (fight) result_.state.end_fight = std::move(*fight);
                else unsupported("End fight", 1, fight.error());
            }
            const auto border = read_border(*level);
            if (!border) return std::unexpected("level.dat: invalid world border");
            result_.state.border = *border;
        }
        // Missing coordinates have defaults. A supplied coordinate must fit
        // both the Int written to level.dat and the stored ground position.
        const auto coordinate = [&](std::string_view key, std::int32_t fallback) -> std::optional<std::int32_t> {
            const auto* field = level->find(key);
            if (!field) return fallback;
            if (!is_integral(field->type()) || field->integer() < INT32_MIN || field->integer() > INT32_MAX)
                return std::nullopt;
            return static_cast<std::int32_t>(field->integer());
        };
        const auto x = coordinate("SpawnX", 0), feet = coordinate("SpawnY", 1), z = coordinate("SpawnZ", 0);
        if (!x) return std::unexpected("level.dat: invalid SpawnX");
        if (!feet || *feet == INT32_MIN) return std::unexpected("level.dat: invalid SpawnY");
        if (!z) return std::unexpected("level.dat: invalid SpawnZ");
        report().spawn = {*x, *feet - 1, *z};
        const auto angle = spawn_angle(*level);
        if (!angle) return std::unexpected("level.dat: invalid SpawnAngle");
        report().spawn_angle = *angle;
        const bool detached_external = external_ && bundle_.rules->id == contracts::portal_rules &&
            (!contracts::within_border(report().spawn) || !bundle_.world.contains_y(report().spawn.y) ||
             (!external_->spatial() && !bundle_.world.contains_y(report().spawn.y + 2)));
        const bool detached_void = report().void_preset &&
            (!valid_void_spawn(report().spawn, bundle_.world, *report().void_preset) || *angle != 0.f);
        if (detached_external || detached_void) {
            // A v15 shared spawn is a command position, not a claim that
            // the generator has a solid, playable surface at this height.
            const contracts::SetWorldSpawn home{{*x, *feet, *z}, *angle};
            if (!options_.read_dimensions || !home.valid())
                return std::unexpected(detached_void ? "level.dat: unsupported void spawn" :
                                        "level.dat: external spawn exceeds the playable bounds");
            result_.state.world_spawn = home;
        }
        return {};
    }

    std::expected<void, std::string> read_regions(const fs::path& dir, bool entities) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return {};
        std::vector<std::pair<std::pair<std::int32_t, std::int32_t>, fs::path>> files;
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (const auto rc = region_coords(e.path().filename().string()); rc && e.is_regular_file()) files.push_back({*rc, e.path()});
        if (ec) return std::unexpected(std::format("cannot list {}: {}", dir.string(), ec.message()));
        std::ranges::sort(files);
        if (std::ranges::adjacent_find(files, [](const auto& a, const auto& b) { return a.first == b.first; }) != files.end())
            return std::unexpected("duplicate region coordinates in " + dir.string());
        const bool strict = options_.read_dimensions || options_.active_spawners() || external_ || report().flat_biome != plains ||
                            (bundle_.rules && bundle_.rules->id == contracts::portal_rules);
        const auto mode = !entities && strict ? NbtFile::flat_biomes : NbtFile::general;
        // An NBT compound cannot recover an overwritten value during
        // substitution. Validate the entire entity record before conversion.
        const bool unique_entity_keys = entities && bundle_.rules && bundle_.rules->id == contracts::portal_rules;
        for (const auto& [rc, path] : files) {
            const auto damaged = [&](ChunkPos pos, const std::string& why) {
                const At at(*this, column_place(pos));
                unsupported(entities ? "entities of a damaged chunk" : "damaged chunk", 1, why);
                if (!entities) terrain_slots_[{pos.x >> 5, pos.z >> 5}].set(slot(pos));
            };
            if (const auto size = fs::file_size(path, ec); !ec && size > 0 && size < 2 * sector) {
                const At at(*this, in_level(path.filename().string()));
                unsupported(entities ? "entity region file" : "region file", 1, "cut within its header");
            }
            auto chunks = read_region(path, rc.first, rc.second, options_.max_chunk_bytes, mode, unique_entity_keys, damaged);
            if (!chunks) return std::unexpected(chunks.error());
            std::ranges::sort(*chunks, {}, [](const StoredChunk& c) { return std::pair{c.pos.x, c.pos.z}; });
            for (auto& c : *chunks) {
                if (upgrade::known(integer(c.root, "DataVersion").value_or(0), bundle_.data_version)) {
                    c.root = upgrade::raise(c.root, entities ? upgrade::Record::entities : upgrade::Record::chunk);
                    ++upgraded_;
                }
                auto ok = entities ? read_entities(c) : read_chunk(c);
                if (!ok) return ok;
            }
        }
        return {};
    }

    // Keep a bit per slot, including incomplete and unsupported terrain.
    // An omitted terrain record must never look like an ungenerated slot.
    static std::size_t slot(ChunkPos pos) { return static_cast<std::size_t>((pos.x & 31) + (pos.z & 31) * 32); }

    std::expected<void, std::string> read_chunk(const StoredChunk& c) {
        terrain_slots_[{c.pos.x >> 5, c.pos.z >> 5}].set(slot(c.pos));
        const auto& root = c.root;
        const auto where = std::format("chunk {} {}", c.pos.x, c.pos.z);
        const At at(*this, column_place(c.pos));
        // Its place in the file decides, as on the official servers. What
        // carries its own position, such as a chest, is then outside.
        if (const auto x = integer(root, "xPos"), z = integer(root, "zPos"); x != c.pos.x || z != c.pos.z)
            unsupported("chunk stored in the place of another", 1,
                        x && z ? std::format("saved as chunk {} {}", *x, *z) : "saved without a position");
        const auto status = text(root, "Status");
        const bool full = status == "minecraft:full" || status == "full";
        const auto version = integer(root, "DataVersion");
        if (full && ++counted_chunks_ > options_.max_chunks) return stop(std::format("more than {} chunks", options_.max_chunks));
        // A column from before 1.18 was finished in a lower world. The official
        // servers set its stage back, keep its blocks and complete what is below.
        const bool raised = !full && root.find("below_zero_retrogen");
        if (version != bundle_.data_version) {
            // Chunks the game has not loaded since an upgrade keep their old version.
            const auto kind = std::format("chunk of DataVersion {}", version ? std::to_string(*version) : "none");
            const auto* old = child(root, "Level", TagType::compound);
            const auto stage = old ? text(*old, "Status") : status;
            if (full) unsupported(kind);
            else if (raised) unsupported(kind, 1, "finished in a lower world");
            else if (!stage || !known_status(*stage)) unsupported(kind, 1, stage ? "stage " + *stage : "no stage");
            else if (*stage == "full" || *stage == "minecraft:full") unsupported(kind);
            else ++proto_chunks_;
            return {};
        }
        if (raised) {
            if (external_) return std::unexpected(where + ": legacy terrain blending in a custom generator");
            unsupported("chunk below_zero_retrogen", 1, std::format("finished in a lower world, stage {}; its blocks are left out", status.value_or("none")));
            return {};
        }
        if (!known_status(status.value_or(""))) {
            unsupported("chunk of an unknown status", 1, status.value_or("none"));
            return {};
        }
        gameplay::ColumnStructures saved;
        const bool active = bundle_.rules && bundle_.rules->id == contracts::portal_rules;
        if (const auto* metadata = root.find("structures"); active) {
            if (metadata && metadata->type() != TagType::compound) {
                if (external_) return std::unexpected(where + ": invalid structures");
                unsupported("chunk structures", 1, "not a compound");
                metadata = nullptr;
            }
            bool indexed = metadata && std::ranges::any_of(metadata->keys(), [&](const auto& key) {
                const auto* entry = child(*metadata, key, TagType::compound);
                return (key != "References" && key != "starts") || !entry || !entry->keys().empty();
            });
            // A partial two-key index cannot be interpreted as a complete
            // one. Keep the historical field-specific substitution option
            // for this case only. Invalid complete indexes remain errors.
            if (indexed && metadata->keys().size() == 1 &&
                (metadata->find("starts") || metadata->find("References"))) {
                const auto& key = metadata->keys().front();
                if (external_) return std::unexpected(where + ": incomplete structures." + key);
                unsupported("chunk structures." + key);
                indexed = false;
            }
            const bool flat = external_ && external_->flat_structures() && report().structures.generate &&
                              dimension_ == contracts::DimensionId::overworld;
            if (!full && (indexed || unfinished_work(root, bundle_.shape(dimension_).sections(), flat))) {
                if (++counted_chunks_ > options_.max_chunks)
                    return stop(std::format("more than {} chunks", options_.max_chunks));
                auto& pending = result_.state.level(dimension_).pending_structures;
                if (pending.size() >= gameplay::PendingStructureColumn::max_columns)
                    return stop(where + ": too many unfinished structure columns");
                protocol::Writer raw;
                nbt::write_network(raw, root);
                if (raw.bytes().size() > pending_room_)
                    return stop(where + ": unfinished structure columns exceed byte limit");
                auto entry = gameplay::PendingStructureColumn::read(bundle_, dimension_, c.pos, raw.bytes());
                if (!entry) {
                    if (external_) return std::unexpected(where + ": " + entry.error());
                    unsupported("unfinished chunk", 1, entry.error());
                    return {};
                }
                pending_room_ -= raw.bytes().size();
                if (!pending.emplace(c.pos, std::move(*entry)).second)
                    return std::unexpected(where + ": duplicate unfinished column");
                ++stored_proto_;
                return {};
            }
            if (indexed) {
                protocol::Writer raw;
                nbt::write_network(raw, *metadata);
                auto parsed = gameplay::ColumnStructures::read(bundle_, dimension_, c.pos, raw.bytes());
                if (parsed) saved = std::move(*parsed);
                else if (external_) return std::unexpected(where + ": " + parsed.error());
                else unsupported("chunk structures", 1, parsed.error());
            }
        }
        // Even an unfinished neighbour can change the density of newly
        // generated columns. Substitution cannot recover that boundary.
        for (const auto* field : {"blending_data", "below_zero_retrogen"}) {
            if (!root.find(field)) continue;
            if (external_) return std::unexpected(where + ": legacy terrain blending in a custom generator");
            unsupported(std::format("chunk {}", field));
        }
        if (const auto* structures = root.find("structures"); !active && structures) {
            if (structures->type() != TagType::compound) unsupported("chunk structures", 1, "not a compound");
            for (const auto& key : structures->keys()) {
                const auto* entries = child(*structures, key, TagType::compound);
                if ((key == "starts" || key == "References") && entries && entries->keys().empty()) continue;
                if (external_) return std::unexpected(where + ": structure terrain in a custom generator");
                unsupported("chunk structures." + key);
            }
        }
        if (const auto* post = root.find("PostProcessing")) {
            if (post->type() != TagType::list || (!post->items().empty() && post->element() != TagType::list)) {
                if (external_) return std::unexpected(where + ": invalid PostProcessing");
                unsupported("chunk PostProcessing");
            } else if (std::ranges::any_of(post->items(), [](const Tag& section) { return !section.items().empty(); })) {
                if (external_) return std::unexpected(where + ": pending PostProcessing in a custom generator");
                unsupported("chunk PostProcessing");
            }
        }
        // LastUpdate is a save timestamp. It neither measures player
        // presence nor sets the epoch for a relative scheduled delay.
        std::int64_t inhabited{};
        if (const auto* counter = root.find("InhabitedTime")) {
            if (counter->type() != TagType::long_ || counter->integer() < 0) unsupported("chunk InhabitedTime");
            else if (counter->integer() && (!full || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
                unsupported("InhabitedTime outside a full v15 column");
            else inhabited = counter->integer();
        }
        if (!full) {
            ++proto_chunks_;
            return {};
        }
        // Both releases can save full terrain outside the playable world.
        // Filter it before multiplying a chunk coordinate by the section width.
        if (!inside_world(c.pos)) {
            unsupported("full chunk outside the world");
            const auto omitted = [&](std::string_view key, const char* kind) {
                if (const auto* list = child(root, key, TagType::list); list && !list->items().empty())
                    unsupported(kind, list->items().size());
            };
            omitted("block_entities", "block entity in a skipped chunk");
            omitted("block_ticks", "scheduled block tick in a skipped chunk");
            omitted("fluid_ticks", "scheduled fluid tick in a skipped chunk");
            return {};
        }
        const auto* sections = child(root, "sections", TagType::list);
        gameplay::ColumnBiomes saved_biomes;
        const bool primary = dimension_ == contracts::DimensionId::overworld;
        const bool has_biomes = sections && std::ranges::any_of(sections->items(), [](const Tag& section) {
            return section.type() == TagType::compound && section.find("biomes");
        });
        if (options_.read_dimensions && (!primary || has_biomes || external_ || report().flat_biome != plains)) {
            const auto fallback = primary ? std::string_view{report().flat_biome} :
                dimension_ == contracts::DimensionId::the_nether ? "minecraft:nether_wastes" : "minecraft:the_end";
            const auto field = gameplay::BiomeField::select(biomes_, dimension_);
            auto parsed = import_biomes(bundle_, dimension_, c.pos, sections, fallback, field);
            if (!parsed && !external_) {
                // The official servers read a biome they do not know as plains.
                const auto why = parsed.error();
                std::set<std::string_view> unknown;
                parsed = import_biomes(bundle_, dimension_, c.pos, sections, fallback, field, &unknown);
                if (parsed)
                    for (const auto name : unknown) unsupported("biomes of a chunk", 1, std::format("{}; plains there", name));
                else unsupported("biomes of a chunk", 1, why + "; the biomes of the generator there");
                if (!parsed) parsed = gameplay::ColumnBiomes{};
            }
            if (!parsed) return std::unexpected(where + ": " + parsed.error());
            saved_biomes = std::move(*parsed);
        } else if (external_ || report().flat_biome != plains) {
            if (auto ok = check_biomes(sections, bundle_.shape(dimension_), report().flat_biome, biomes_, c.pos); !ok) {
                if (external_) return std::unexpected(where + ": " + ok.error());
                unsupported("biomes of a chunk", 1, ok.error() + "; the biomes of the generator there");
            }
        }
        ++report().chunks;
        imported_.insert(c.pos);
        // read_tick converts each relative delay to a tick on this clock.
        // The first load shifts only the time elapsed since import.
        result_.state.level(dimension_).chunks.push_back(
            {.pos = c.pos, .level = gameplay::ChunkLevel::unloaded, .saved_at = time_,
             .biomes = std::move(saved_biomes), .inhabited_time = inhabited, .structures = std::move(saved)});
        if (sections)
            for (const auto& s : sections->items())
                if (s.type() == TagType::compound)
                    if (auto ok = spare(read_section(c.pos, s, where), "chunk section"); !ok) return ok;
        if (const auto* list = child(root, "block_entities", TagType::list))
            for (const auto& be : list->items())
                if (be.type() == TagType::compound) {
                    const auto position = saved_position(be);
                    const auto id = text(be, "id").value_or("without an id");
                    const At spot(*this, position ? in_level(std::format("block {} {} {}", position->x, position->y, position->z)) : place_,
                                  subject(be));
                    auto saved = read_block_entity(c.pos, be, where);
                    if (!saved && options_.unsupported == Unsupported::substitute &&
                        (id == "minecraft:mob_spawner" || id == "minecraft:trial_spawner")) {
                        std::vector<std::string> lost;
                        if (const auto fixed = without_spawn_gear(be, lost); fixed && read_block_entity(c.pos, *fixed, where)) {
                            for (const auto& field : lost) unsupported(id + " field " + field);
                            continue;
                        }
                    }
                    if (auto ok = spare(std::move(saved), "block entity " + id); !ok) return ok;
                }
        std::map<BlockPos, std::string> registry_targets;
        for (const auto& [key, fluid] : {std::pair{"block_ticks", false}, std::pair{"fluid_ticks", true}})
            if (const auto* list = child(root, key, TagType::list))
                for (const auto& t : list->items())
                    if (t.type() == TagType::compound)
                        if (auto ok = spare(read_tick(c.pos, t, fluid, where, registry_targets), "scheduled tick"); !ok) return ok;
        return {};
    }

    static bool known_status(std::string_view name) {
        if (name.starts_with("minecraft:")) name.remove_prefix(10);
        constexpr std::string_view stages[]{"empty", "structure_starts", "structure_references", "biomes", "noise", "surface",
                                            "carvers", "features", "initialize_light", "light", "spawn", "full"};
        return std::ranges::find(stages, name) != std::end(stages);
    }
    std::expected<void, std::string> read_section(ChunkPos chunk, const Tag& s, const std::string& where) {
        const auto* states = child(s, "block_states", TagType::compound);
        if (!states) return {}; // light-only sections above and below the world
        const auto y = integer(s, "Y");
        const auto min_section = bundle_.shape(dimension_).min_y >> 4;
        if (!y || *y < min_section || *y >= min_section + bundle_.shape(dimension_).sections())
            return std::unexpected(std::format("{}: section outside the world height", where));
        const auto* palette = child(*states, "palette", TagType::list);
        if (!palette || palette->items().empty() || palette->items().size() > 4096)
            return std::unexpected(std::format("{}: section {} has no valid palette", where, *y));
        std::vector<std::optional<BlockState>> mapped;
        for (const auto& entry : palette->items()) {
            if (entry.type() != TagType::compound) return std::unexpected(std::format("{}: malformed palette entry", where));
            const auto name = text(entry, "Name").value_or("");
            const auto notation = notation_of(entry);
            auto s = content_.block(notation);
            if (!s) {
                substituted_.insert(notation);
                s = content_.corrected(entry);
                if (!s) s = options_.unsupported == Unsupported::substitute ? content_.substitute(name) : std::nullopt;
                if (!s) s = gameplay::blocks::air();
            }
            mapped.push_back(s);
        }
        std::array<std::uint32_t, 4096> index{};
        if (palette->items().size() > 1) {
            const auto* data = child(*states, "data", TagType::long_array);
            const auto bits = std::max(4u, static_cast<unsigned>(std::bit_width(palette->items().size() - 1)));
            const auto per_long = 64 / bits;
            if (!data || data->array().size() != (4096 + per_long - 1) / per_long)
                return std::unexpected(std::format("{}: section {} has a block array of the wrong length", where, *y));
            for (std::size_t i = 0; i < 4096; ++i) {
                const auto word = static_cast<std::uint64_t>(data->array()[i / per_long]);
                index[i] = static_cast<std::uint32_t>((word >> ((i % per_long) * bits)) & ((1ULL << bits) - 1));
                if (index[i] >= palette->items().size())
                    return std::unexpected(std::format("{}: section {} indexes outside its palette", where, *y));
            }
        }
        std::vector<std::size_t> counts(palette->items().size());
        for (std::size_t i = 0; i < 4096; ++i) ++counts[index[i]];
        for (std::size_t p = 0; p < palette->items().size(); ++p) {
            const auto notation = notation_of(palette->items()[p]);
            if (counts[p] == 0 || !substituted_.contains(notation)) continue;
            const auto first = static_cast<std::int32_t>(std::ranges::find(index, static_cast<std::uint32_t>(p)) - index.begin());
            const At at(*this, in_level(std::format("block {} {} {}", chunk.x * 16 + (first & 15), *y * 16 + (first >> 8),
                                                    chunk.z * 16 + (first >> 4 & 15))));
            const auto instead = content_.info(*mapped[p]);
            unsupported("block " + text(palette->items()[p], "Name").value_or("?"), counts[p],
                        std::format("{}read as {}", counts[p] > 1 ? "the first in its section; " : "",
                                    notation_of(state_tag(instead))));
        }
        for (std::size_t i = 0; i < 4096; ++i) {
            const auto s = *mapped[index[i]];
            if (s == gameplay::blocks::air()) continue;
            result_.state.level(dimension_).blocks.push_back({BlockPos{chunk.x * 16 + static_cast<std::int32_t>(i & 15),
                                                     static_cast<std::int32_t>(*y) * 16 + static_cast<std::int32_t>(i >> 8),
                                                     chunk.z * 16 + static_cast<std::int32_t>((i >> 4) & 15)},
                                            s.raw()});
            ++report().blocks;
        }
        return {};
    }

    std::optional<BlockState> block_at(BlockPos p) const {
        // Blocks of the current chunk were appended last; search from the end.
        for (auto it = result_.state.level(dimension_).blocks.rbegin(); it != result_.state.level(dimension_).blocks.rend(); ++it) {
            if (contracts::chunk_of(it->first) != contracts::chunk_of(p)) break;
            if (it->first == p) return BlockState::decode(it->second).value();
        }
        return std::nullopt;
    }

    // Reads the items of a container; returns false when one is unsupported.
    bool read_items(const Tag& be, BlockEntity& out, const std::string& kind) {
        const auto* items = child(be, "Items", TagType::list);
        if (!items) {
            if (be.find("Items")) unsupported(kind + " contents", 1, "not a list");
            return !be.find("Items");
        }
        bool all = true;
        const auto name = [](const Tag& item) {
            return std::format("{}{}{}", text(item, "id").value_or("an item"), subject(item).empty() ? "" : " ", subject(item));
        };
        // Both official servers keep the last item of a slot. When that one
        // cannot be read, 1.21.4 empties the slot and 1.21.8 keeps the one before.
        std::vector<const Tag*> held(out.slots.size());
        for (const auto& item : items->items()) {
            if (item.type() != TagType::compound) {
                unsupported(kind + " item", 1, "not a compound");
                all = false;
                continue;
            }
            const auto slot = integer(item, "Slot");
            if (!slot || *slot < 0 || static_cast<std::size_t>(*slot) >= out.slots.size()) {
                const At at(*this, place_, name(item));
                unsupported(kind + " slot outside the container");
                all = false;
                continue;
            }
            const auto index = static_cast<std::size_t>(*slot);
            auto stack = read_item(item);
            if (!stack) all = false;
            if (!stack && bundle_.protocol != 769) continue;
            if (held[index]) {
                const At at(*this, place_, name(*held[index]));
                unsupported(kind + " slot used twice", 1, std::format("slot {}, taken by {}", index, name(item)));
                all = false;
            }
            held[index] = stack ? &item : nullptr;
            out.slots[index] = stack ? std::move(*stack) : contracts::ItemStack{};
        }
        return all;
    }

    // How often a furnace used each recipe since its last experience was taken.
    void read_recipes_used(const Tag& used, BlockEntity& out) {
        if (used.type() != TagType::compound) return unsupported("furnace recipe history", 1, "not a compound");
        std::map<std::string, std::int32_t> counts;
        for (std::size_t k = 0; k < used.keys().size(); ++k) {
            const auto& key = used.keys()[k];
            const auto& n = used.items()[k];
            const auto id = key.contains(':') ? key : "minecraft:" + key;
            if (key.starts_with(':') || !protocol::valid_identifier(id) || !is_integral(n.type()) || n.integer() < 1 || n.integer() > INT32_MAX) {
                unsupported("furnace recipe history", 1, "recipe " + key);
                continue;
            }
            const auto count = static_cast<std::int32_t>(n.integer());
            const auto [it, inserted] = counts.emplace(id, count);
            if (inserted) continue;
            // The same recipe with and without its namespace: 1.21.4 keeps the
            // first count, 1.21.8 the last.
            unsupported("furnace recipe history", 1, "two counts for " + id);
            if (bundle_.protocol != 769) it->second = count;
        }
        out.recipes_used.assign(counts.begin(), counts.end());
    }

    // A spawner as just placed, which draws nothing until it is given a kind.
    static bool empty_spawner(const Tag& be) {
        for (std::size_t i = 0; i < be.keys().size(); ++i) {
            const auto& key = be.keys()[i];
            const auto& value = be.items()[i];
            if (key == "id" || key == "x" || key == "y" || key == "z") continue;
            constexpr std::pair<std::string_view, std::int16_t> fresh[]{
                {"Delay", 20}, {"MinSpawnDelay", 200}, {"MaxSpawnDelay", 800}, {"SpawnCount", 4},
                {"MaxNearbyEntities", 6}, {"RequiredPlayerRange", 16}, {"SpawnRange", 4}};
            const auto* number = std::ranges::find(fresh, key, &std::pair<std::string_view, std::int16_t>::first);
            const bool plain = number != std::end(fresh) ? value == Tag::short_(number->second)
                             : key == "keepPacked"       ? value == Tag::byte(0)
                             : key == "components"       ? value.type() == TagType::compound && value.keys().empty()
                             : key == "SpawnPotentials"  ? value.type() == TagType::list && value.items().empty()
                                                         : false;
            if (!plain) return false;
        }
        return true;
    }

    // A placed head or enchanting table stores its name outside the component
    // map (clicking_keepsakes). Mining needs the item form again. Keep the
    // whole record opaque if any field would be lost on the next export.
    contracts::ComponentPatch placed_components(BlockState block, const Tag& kept) const {
        if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules) return {};
        const auto type = gameplay::registry::block_entity_type(block.registry_state());
        if (type != "skull" && type != "enchanting_table") return {};
        const auto* components = kept.find("components");
        if (components && components->type() != TagType::compound) return {};
        auto fields = components ? *components : Tag::compound();
        if (const auto* name = kept.find(type == "skull" ? "custom_name" : "CustomName"))
            fields.set("minecraft:custom_name", *name);
        if (type == "skull") {
            for (const auto* key : {"profile", "note_block_sound"})
                if (const auto* field = kept.find(key)) fields.set("minecraft:" + std::string(key), *field);
        }
        auto patch = content_.patch(&fields);
        if (!patch || patch->damage || patch->rest.empty()) return {};
        auto saved = default_block_entity(block.registry_state(), bundle_.schema.content_release);
        if (!content_.save_placed(patch->rest, type, saved)) return {};
        // Older Circuit exports also wrote the empty map on 1.21.4.
        if (components && components->keys().empty() && !saved.find("components")) saved.set("components", *components);
        if (protocol::nbt::canonical(saved) != kept) return {};
        return std::move(patch->rest);
    }

    std::expected<void, std::string> read_block_entity(ChunkPos chunk, const Tag& be, const std::string& where) {
        const auto id = text(be, "id").value_or("");
        const auto position = saved_position(be);
        if (!position) return std::unexpected(std::format("{}: block entity {} without a valid position", where, id));
        const auto pos = *position;
        if (contracts::chunk_of(pos) != chunk) return std::unexpected(std::format("{}: block entity {} outside its chunk", where, id));
        const auto block = block_at(pos);
        const auto expect = [&](BlockType t) { return block && block->is(t); };
        BlockEntity out;
        if (options_.active_spawners() &&
            (id == "minecraft:mob_spawner" || (block && gameplay::is_passive_spawner(*block)))) {
            if (!block || !gameplay::is_passive_spawner(*block))
                return std::unexpected(where + ": configured spawner without a spawner block");
            out.kind = BlockType::other;
            if (empty_spawner(be)) return {}; // a block without a record is one
            out.spawner = read_spawner(be, pos, out.plan, bundle_, options_.read_mob_spawners);
            if (!out.spawner || !out.valid_spawner() || !out.bound_protocol(bundle_.protocol))
                return std::unexpected(where + ": unsupported, incomplete or invalid configured spawner");
            if (!block_entities_.emplace(pos, std::move(out)).second)
                return std::unexpected(where + ": duplicate spawner");
            ++report().block_entities;
            return {};
        }
        if (block && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            gameplay::editor_cell::kind(*block) != gameplay::editor_cell::Kind::none) {
            if (auto record = read_editor_data(be, *block, bundle_.protocol, true)) {
                out.kind = BlockType::other;
                out.editor = std::move(*record);
                if (!block_entities_.emplace(pos, std::move(out)).second)
                    return std::unexpected(where + ": duplicate structure or jigsaw block");
                ++report().block_entities;
                return {};
            }
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            (id == "minecraft:command_block" || (block && gameplay::command_cell::mode(*block)))) {
            auto data = read_command_data(be, bundle_.protocol);
            if (!data || !block || !gameplay::command_cell::mode(*block))
                return std::unexpected(where + ": invalid or unmatched command block");
            out.kind = BlockType::other;
            out.program = contracts::CommandRecord(std::move(*data));
            if (!block_entities_.emplace(pos, std::move(out)).second)
                return std::unexpected(where + ": duplicate command block");
            ++report().block_entities;
            return {};
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            (id == "minecraft:trial_spawner" || id == "minecraft:vault" || (block && gameplay::trial_cell::block(*block)))) {
            if (!block || id.empty()) return std::unexpected(where + ": unmatched trial device");
            auto cell = read_trial_cell(bundle_, be, *block, [&](const Tag& tag) -> std::optional<contracts::ItemStack> {
                auto item = content_.stack(tag);
                if (!item) return {};
                return std::move(*item);
            });
            if (!cell) return std::unexpected(where + ": invalid trial device");
            if (!block_entities_.emplace(pos, std::move(*cell)).second)
                return std::unexpected(where + ": duplicate trial device");
            ++report().block_entities;
            return {};
        }
        // These readers also serve inputs without item components. Give
        // them just the block fields, and activate only a complete record.
        const auto with_components = [&](auto read) -> std::optional<BlockEntity> {
            const auto* fields = be.find("components");
            if (!fields || fields->keys().empty()) return read(be);
            auto patch = content_.patch(fields);
            if (!patch || patch->damage) return {};
            Tag saved;
            if (!content_.save(patch->rest, std::nullopt, saved) ||
                protocol::nbt::canonical(saved) != protocol::nbt::canonical(*fields)) return {};
            auto body = Tag::compound();
            for (std::size_t i = 0; i < be.keys().size(); ++i)
                if (be.keys()[i] != "components") body.set(be.keys()[i], be.items()[i]);
            auto record = read(body);
            if (record) record->components = std::move(patch->rest);
            return record;
        };
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            (id == "minecraft:conduit" || (block && gameplay::conduit::block(*block)))) {
            auto record = with_components([&](const Tag& body) -> std::optional<BlockEntity> {
                auto data = read_conduit_data(body, bundle_.protocol);
                if (!data) return {};
                BlockEntity box;
                box.kind = BlockType::other;
                box.conduit = gameplay::conduit::Record(std::move(*data));
                return box;
            });
            if (!record || !block || !gameplay::conduit::block(*block))
                return std::unexpected(where + ": invalid or unmatched conduit");
            if (!block_entities_.emplace(pos, std::move(*record)).second)
                return std::unexpected(where + ": duplicate conduit");
            ++report().block_entities;
            return {};
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            (id == "minecraft:end_gateway" || (block && gameplay::gateway::block(*block)))) {
            auto data = read_gateway_data(be, bundle_.protocol);
            if (!data || !block || !gameplay::gateway::block(*block))
                return std::unexpected(where + ": invalid or unmatched end gateway");
            out.kind = BlockType::other;
            out.gateway = std::move(*data);
            if (!block_entities_.emplace(pos, std::move(out)).second)
                return std::unexpected(where + ": duplicate end gateway");
            ++report().block_entities;
            return {};
        }
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            (id == "minecraft:sculk_catalyst" || (block && gameplay::catalyst::block(*block)))) {
            auto data = read_catalyst_data(be, bundle_.protocol);
            if (!data || !block || !gameplay::catalyst::block(*block))
                return std::unexpected(where + ": invalid or unmatched sculk catalyst");
            out.kind = BlockType::other;
            out.catalyst = std::move(*data);
            if (!block_entities_.emplace(pos, std::move(out)).second)
                return std::unexpected(where + ": duplicate sculk catalyst");
            ++report().block_entities;
            return {};
        }
        if (block && gameplay::vibration::shrieker(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            if (auto data = read_shrieker_data(be, bundle_.protocol)) {
                BlockEntity box;
                box.kind = BlockType::other;
                box.shrieker = std::move(*data);
                if (!block_entities_.emplace(pos, std::move(box)).second)
                    return std::unexpected(where + ": duplicate shrieker");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::vibration::sensor(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            auto record = with_components([&](const Tag& body) -> std::optional<BlockEntity> {
                auto data = read_sensor_data(body, bundle_.protocol, gameplay::vibration::calibrated(*block));
                if (!data) return {};
                BlockEntity box;
                box.kind = BlockType::other;
                box.sensor = std::move(*data);
                return box;
            });
            if (record) {
                if (!block_entities_.emplace(pos, std::move(*record)).second)
                    return std::unexpected(where + ": duplicate sensor");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::is_sign(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            // Styled, filtered or extended faces remain opaque. Do not
            // grant a plain-text edit that could destroy their data.
            auto record = with_components([&](const Tag& body) -> std::optional<BlockEntity> {
                auto sign = read_sign_data(body, bundle_.protocol, gameplay::hanging_sign(*block));
                if (!sign) return {};
                BlockEntity box;
                box.kind = BlockType::other;
                box.sign = std::move(*sign);
                return box;
            });
            if (record) {
                if (!block_entities_.emplace(pos, std::move(*record)).second)
                    return std::unexpected(where + ": duplicate sign");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::is_campfire(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:campfire") {
            // Unrecognized extensions stay opaque below. Never activate a
            // partial inventory or reinterpret an unknown cooking clock.
            const auto record = [&]() -> std::optional<BlockEntity> {
                for (const auto& key : be.keys()) {
                    if (key == "id" || key == "x" || key == "y" || key == "z" || key == "components" ||
                        key == "Items" || key == "CookingTimes" || key == "CookingTotalTimes") continue;
                    if (key == "keepPacked" && integer(be, key) == 0) continue;
                    return {};
                }
                BlockEntity box;
                box.kind = BlockType::other;
                box.slots.resize(4);
                auto& times = box.campfire.emplace();
                auto patch = content_.patch(be.find("components"));
                if (!patch || patch->damage) return {};
                box.components = std::move(patch->rest);
                const auto read_clock = [&](const char* name, auto& values) {
                    const auto* timer = be.find(name);
                    if (!timer) return true;
                    if (timer->type() != TagType::int_array) return false;
                    // Both releases zero-fill a short array and ignore
                    // entries beyond the fourth physical position.
                    const auto n = std::min(values.size(), timer->array().size());
                    for (std::size_t i = 0; i < n; ++i) values[i] = static_cast<std::int32_t>(timer->array()[i]);
                    return true;
                };
                if (!read_clock("CookingTimes", times.progress) || !read_clock("CookingTotalTimes", times.total))
                    return {};
                if (const auto* list = be.find("Items")) {
                    if (list->type() != TagType::list || list->items().size() > box.slots.size() ||
                        (list->element() != TagType::end && list->element() != TagType::compound)) return {};
                    for (const auto& item : list->items()) {
                        for (const auto& key : item.keys())
                            if (key != "id" && key != "count" && key != "Slot" && key != "components") return {};
                        const auto slot = integer(item, "Slot");
                        if (!slot || *slot < 0 || *slot >= 4 || !box.slots[*slot].empty() ||
                            (item.find("count") && !integer(item, "count"))) return {};
                        auto stack = content_.stack(item);
                        if (!stack) return {};
                        box.slots[*slot] = std::move(*stack);
                    }
                }
                if (!box.valid_campfire() || !box.bound_protocol(bundle_.protocol)) return {};
                return box;
            }();
            if (record) {
                if (!block_entities_.emplace(pos, *record).second) return std::unexpected(where + ": duplicate campfire");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::heart_block(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:creaking_heart") {
            if (auto record = read_heart(be, bundle_.protocol)) {
                if (!block_entities_.emplace(pos, std::move(*record)).second)
                    return std::unexpected(where + ": duplicate heart");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::hive_block(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:beehive") {
            if (auto record = with_components([&](const Tag& body) { return read_hive(body, bundle_.protocol); })) {
                if (!block_entities_.emplace(pos, std::move(*record)).second)
                    return std::unexpected(where + ": duplicate hive");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::brushable(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:brushable_block") {
            auto record = with_components([&](const Tag& body) {
                return read_excavation(body, bundle_.protocol, [&](const Tag& item) { return content_.stack(item); });
            });
            if (record) {
                if (!block_entities_.emplace(pos, std::move(*record)).second)
                    return std::unexpected(where + ": duplicate brushable block");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::is_decorated_pot(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:decorated_pot") {
            // Preserve unknown or unavailable tables as opaque pot data.
            // Never expose an empty slot in their place.
            const auto record = [&]() -> std::optional<BlockEntity> {
                for (const auto& key : be.keys()) {
                    if (key == "id" || key == "x" || key == "y" || key == "z" ||
                        key == "item" || key == "sherds" || key == "components" ||
                        key == "LootTable" || key == "LootTableSeed") continue;
                    if (key == "keepPacked" && integer(be, key) == 0) continue;
                    return {};
                }
                BlockEntity box;
                box.kind = BlockType::other;
                box.pot_sherds = gameplay::brick_sides;
                box.slots.resize(1);
                auto patch = content_.patch(be.find("components"));
                if (!patch || patch->damage) return {};
                box.components = std::move(patch->rest);
                if (const auto* sides = be.find("sherds")) {
                    if (sides->type() != TagType::list || sides->items().size() > 4 ||
                        (sides->element() != TagType::string && sides->element() != TagType::end)) return {};
                    for (std::size_t i = 0; i < sides->items().size(); ++i) {
                        const auto piece = content_.item(sides->items()[i].text());
                        if (!piece) return {};
                        (*box.pot_sherds)[i] = *piece;
                    }
                }
                if (const auto* item = be.find("item")) {
                    if (item->type() != TagType::compound ||
                        (item->find("count") && !integer(*item, "count"))) return {};
                    for (const auto& key : item->keys())
                        if (key != "id" && key != "count" && key != "components") return {};
                    auto stack = content_.stack(*item);
                    if (!stack) return {};
                    box.slots.front() = std::move(*stack);
                }
                if (be.find("LootTable") || be.find("LootTableSeed")) {
                    const auto table = text(be, "LootTable");
                    const auto* seed = child(be, "LootTableSeed", TagType::long_);
                    if (be.find("item") || !table || (be.find("LootTableSeed") && !seed) || !options_.entity_namespace) return {};
                    const auto* data = options_.loot_data;
                    if (!data && options_.players) data = options_.players->game;
                    box.loot = {gameplay::DeferredLoot::Table::named, seed ? seed->integer() : 0, *table};
                    if (!gameplay::can_open_loot(data, box.loot)) return {};
                }
                if (!box.valid_pot()) return {};
                return box;
            }();
            if (record) {
                if (!block_entities_.emplace(pos, *record).second) return std::unexpected(where + ": duplicate decorated pot");
                ++report().block_entities;
                return {};
            }
        }
        if (block && gameplay::jukebox_record(*block) && bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
            id == "minecraft:jukebox") {
            // Only a lossless slot and clock become active. Retain opaque
            // extensions (including mismatched item/state pairs) below.
            const auto record = [&]() -> std::optional<BlockEntity> {
                for (const auto& key : be.keys()) {
                    if (key == "id" || key == "x" || key == "y" || key == "z" ||
                        key == "components" || key == "RecordItem" || key == "ticks_since_song_started") continue;
                    if (key == "keepPacked" && integer(be, key) == 0) continue;
                    return {};
                }
                BlockEntity box;
                box.kind = BlockType::other;
                box.jukebox_ticks = -1;
                box.slots.resize(1);
                auto patch = content_.patch(be.find("components"));
                if (!patch || patch->damage) return {};
                box.components = std::move(patch->rest);
                if (const auto* item = be.find("RecordItem")) {
                    if (item->type() != TagType::compound ||
                        (item->find("count") && integer(*item, "count") != 1)) return {};
                    for (const auto& key : item->keys())
                        if (key != "id" && key != "count" && key != "components") return {};
                    auto disc = content_.stack(*item);
                    if (!disc || disc->count != 1) return {};
                    box.slots.front() = std::move(*disc);
                }
                if (const auto* elapsed = be.find("ticks_since_song_started")) {
                    if (elapsed->type() != TagType::long_ || elapsed->integer() < 0) return {};
                    box.jukebox_ticks = elapsed->integer();
                }
                if (!box.valid_jukebox() || !gameplay::jukebox_matches(*block, box)) return {};
                return box;
            }();
            if (record) {
                if (!block_entities_.emplace(pos, *record).second) return std::unexpected(where + ": duplicate jukebox");
                ++report().block_entities;
                return {};
            }
        }
        if (block && block->is(BlockType::other)) {
            // A block without rules of its own keeps its block entity as saved.
            auto kept = Tag::compound();
            for (std::size_t i = 0; i < be.keys().size(); ++i)
                if (be.keys()[i] != "x" && be.keys()[i] != "y" && be.keys()[i] != "z") kept.set(be.keys()[i], be.items()[i]);
            kept = protocol::nbt::canonical(kept);
            protocol::Writer w;
            protocol::nbt::write_network(w, kept);
            if (w.bytes().size() > BlockEntity::max_saved_bytes) {
                unsupported("block entity " + id, 1, std::format("{} bytes of data", w.bytes().size()));
                return {};
            }
            out.kind = BlockType::other;
            out.components = placed_components(*block, kept);
            if (out.components.empty()) out.saved = contracts::Blob(w.take());
            if (!block_entities_.emplace(pos, std::move(out)).second) return std::unexpected(std::format("{}: duplicate block entity", where));
            ++report().block_entities;
            return {};
        }
        const auto read_components = [&] {
            std::vector<contracts::ComponentPatch::Added> extra;
            if (const auto* name = be.find("CustomName")) {
                auto value = content_.custom_name(*name);
                if (value) extra.push_back(std::move(*value));
                else unsupported(std::format("block entity {} with {}", id, value.error()));
            }
            bool locked{};
            if (const auto* lock = be.find("lock"); lock && (lock->type() != TagType::compound || !lock->keys().empty())) {
                // Both recordings use the single-item predicate. It is
                // stored as a component, independent of the custom name.
                if ((id == "minecraft:beacon" || id == "minecraft:chest") &&
                    lock->keys().size() == 1 && child(*lock, "items", TagType::string)) {
                    auto component = Tag::compound();
                    component.set("minecraft:lock", *lock);
                    if (auto value = content_.patch(&component); value && value->rest.added().size() == 1) {
                        extra.push_back(value->rest.added().front());
                        locked = true;
                    }
                }
                if (!locked) unsupported(std::format("block entity {} with lock", id));
            }
            if (auto patch = content_.patch(be.find("components"), std::move(extra)); !patch || patch->damage)
                unsupported(std::format("block entity {} with {}", id, patch ? "a damage component" : patch.error()));
            else {
                out.components = std::move(patch->rest);
                if (locked) note(std::format("{} {} {}: {} lock preserved but not enforced during play", pos.x, pos.y, pos.z, id));
            }
        };
        // The creation flag belongs to the world. A chest may have been
        // moved, opened or removed, or the same table set independently.
        // A table the server does not have leaves an empty chest, as on the
        // official servers, and the report names the table.
        if (bundle_.rules->id == contracts::portal_rules && (be.find("LootTable") || be.find("LootTableSeed"))) {
            const auto* seed = child(be, "LootTableSeed", TagType::long_);
            const auto table = text(be, "LootTable");
            const bool chest = expect(BlockType::chest) &&
                id == (block->variant() == 1 ? "minecraft:trapped_chest" : "minecraft:chest");
            const bool barrel = expect(BlockType::barrel) && id == "minecraft:barrel";
            const bool hopper = expect(BlockType::hopper) && id == "minecraft:hopper";
            const bool box = expect(BlockType::shulker_box) && id == "minecraft:shulker_box";
            const bool device = expect(BlockType::dispenser) &&
                id == (block->variant() == 1 ? "minecraft:dropper" : "minecraft:dispenser");
            if (!options_.entity_namespace || !(chest || barrel || hopper || box || device) ||
                !table || (be.find("LootTableSeed") && !seed))
                return std::unexpected(where + ": unsupported deferred loot table, seed or host");
            const auto drawn = seed ? seed->integer() : 0;
            for (const auto& key : be.keys()) {
                if (key == "id" || key == "x" || key == "y" || key == "z" ||
                    key == "LootTable" || key == "LootTableSeed" || (hopper && key == "TransferCooldown")) continue;
                if (key == "keepPacked" && child(be, key, TagType::byte_) && !be.find(key)->integer()) continue;
                if (key == "CustomName" || key == "components" || key == "lock") continue;
                unsupported(std::format("sealed block entity {} with {}", id, key));
            }
            out = {block->type(), 0, std::vector<contracts::ItemStack>(gameplay::container_size(block->type())), 0};
            read_components();
            if (hopper && be.find("TransferCooldown")) {
                const auto cooldown = integer(be, "TransferCooldown");
                if (!cooldown || *cooldown < -1 || *cooldown > 255)
                    return std::unexpected(where + ": invalid hopper cooldown");
                out.cooldown = static_cast<std::int16_t>(*cooldown);
            }
            if (*table == gameplay::DeferredLoot::bonus_name) {
                if (!chest || block->variant() != 0)
                    return std::unexpected(where + ": invalid host for the bonus chest");
                out.loot = {gameplay::DeferredLoot::Table::spawn_bonus_chest, drawn};
            } else {
                const auto* data = options_.loot_data;
                if (!data && options_.players) data = options_.players->game;
                out.loot = {gameplay::DeferredLoot::Table::named, drawn, *table};
                if (!out.valid_loot() || !gameplay::can_open_loot(data, out.loot))
                    return std::unexpected(where + ": unavailable named loot table " + *table);
            }
            if (!block_entities_.emplace(pos, std::move(out)).second)
                return std::unexpected(where + ": duplicate loot chest");
            ++report().block_entities;
            return {};
        }
        for (const auto* field : {"LootTable", "LootTableSeed"})
            if (const auto* f = be.find(field); f && !(f->type() == TagType::compound && f->keys().empty()))
                unsupported(std::format("block entity {} with {}", id, field));
        if (integer(be, "keepPacked").value_or(0) != 0) unsupported(std::format("block entity {} with keepPacked", id));
        read_components();
        const auto components = out.components;
        if ((id == "minecraft:chest" || id == "minecraft:trapped_chest") && expect(BlockType::chest)
            && (block->variant() == 1) == (id == "minecraft:trapped_chest")) {
            out = {BlockType::chest, 0, std::vector<contracts::ItemStack>(27), 0};
            read_items(be, out, "chest");
        } else if (id == "minecraft:chiseled_bookshelf" && expect(BlockType::chiseled_bookshelf)) {
            // Its books and the last slot touched (-1: none).
            out = {BlockType::chiseled_bookshelf, 0, std::vector<contracts::ItemStack>(6), 0};
            read_items(be, out, "chiseled_bookshelf");
            out.signal = static_cast<std::uint8_t>(std::clamp<std::int64_t>(integer(be, "last_interacted_slot").value_or(-1), -1, 5) + 1);
        } else if (id == "minecraft:shulker_box" && expect(BlockType::shulker_box)) {
            // The block entity of every color is a shulker_box.
            out = {BlockType::shulker_box, 0, std::vector<contracts::ItemStack>(27), 0};
            read_items(be, out, "shulker_box");
        } else if (id == "minecraft:barrel" && expect(BlockType::barrel)) {
            out = {BlockType::barrel, 0, std::vector<contracts::ItemStack>(27), 0};
            read_items(be, out, "barrel");
        } else if (id == "minecraft:hopper" && expect(BlockType::hopper)) {
            out = {BlockType::hopper, 0, std::vector<contracts::ItemStack>(5), 0};
            read_items(be, out, "hopper");
            const auto timer = integer(be, "TransferCooldown");
            // Keep the historical clamp for older rules and explicit substitution.
            out.cooldown = static_cast<std::int16_t>(std::clamp<std::int64_t>(timer.value_or(0), 0, 8));
            if (bundle_.rules && contracts::has_player_rules(bundle_.rules->id) && be.find("TransferCooldown")) {
                if (!timer || *timer < -1 || *timer > 255) unsupported("hopper TransferCooldown");
                else out.cooldown = static_cast<std::int16_t>(*timer);
            }
        } else if ((id == "minecraft:dispenser" || id == "minecraft:dropper") && expect(BlockType::dispenser)
                   && (block->variant() == 1) == (id == "minecraft:dropper")) {
            out = {BlockType::dispenser, 0, std::vector<contracts::ItemStack>(9), 0};
            read_items(be, out, id == "minecraft:dropper" ? "dropper" : "dispenser");
        } else if ((id == "minecraft:furnace" || id == "minecraft:smoker" || id == "minecraft:blast_furnace") && expect(BlockType::furnace)
                   && block->variant() == (id == "minecraft:smoker" ? 1 : id == "minecraft:blast_furnace" ? 2 : 0)) {
            out = {BlockType::furnace, 0, std::vector<contracts::ItemStack>(3), 0};
            read_items(be, out, std::string(id.substr(10)));
            // Its times, and the recipes it cooked (the experience a player
            // takes) with their counts.
            if (const auto* used = be.find("RecipesUsed")) read_recipes_used(*used, out);
            // Shorts. An official server that cooks for longer than one holds
            // saves a time below zero, from which the real one cannot be told.
            const auto time = [&](std::string_view key) -> std::int32_t {
                const auto value = static_cast<std::int16_t>(integer(be, key).value_or(0));
                if (value >= 0) return value;
                unsupported("furnace time", 1, std::format("{} {}", key, value));
                return 0;
            };
            out.cook_time = time("cooking_time_spent");
            out.cook_total = time("cooking_total_time");
            out.lit_time = time("lit_time_remaining");
            out.lit_total = time("lit_total_time");
        } else if (id == "minecraft:beacon" && expect(BlockType::beacon)) {
            // Its levels and powers (a power that is not a beacon's counts as
            // none); its beam is found at its next cycle.
            out = {BlockType::beacon, 0, {}, 0};
            out.levels = static_cast<std::uint8_t>(std::clamp<std::int64_t>(integer(be, "Levels").value_or(0), 0, 4));
            const auto power = [&](std::string_view key) -> std::uint8_t {
                const auto* name = child(be, key, TagType::string);
                const auto effect = name ? gameplay::effects::id(name->text()) : std::nullopt;
                return effect && gameplay::effects::is_beacon_power(*effect) ? static_cast<std::uint8_t>(*effect + 1) : std::uint8_t{0};
            };
            out.primary = power("primary_effect");
            out.secondary = power("secondary_effect");
        } else if (id == "minecraft:ender_chest" && expect(BlockType::ender_chest)) {
            // Nothing of its own: the contents are each player's.
            out = {BlockType::ender_chest, 0, {}, 0};
        } else if (id == "minecraft:lectern" && expect(BlockType::lectern)) {
            // Its book and the page it is open at (none without a book).
            out = {BlockType::lectern, 0, {}, 0};
            if (const auto* book = child(be, "Book", TagType::compound)) {
                if (auto stack = read_item(*book)) {
                    out.slots = {std::move(*stack)};
                    // Loading a blank writable book without Page selects
                    // -1. Inserting it by hand starts on 0 (clicks.txt).
                    const auto& held = out.slots.front();
                    const int first = bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                        held.item == gameplay::items::writable_book && held.count == 1 && held.components.empty() ? -1 : 0;
                    out.cook_time = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(be, "Page").value_or(first), first, 32767));
                }
            }
        } else if (id == "minecraft:brewing_stand" && expect(BlockType::brewing_stand)) {
            out = {BlockType::brewing_stand, 0, std::vector<contracts::ItemStack>(5), 0};
            read_items(be, out, "brewing_stand");
            // Its brew time and fuel. The ingredient it brews with is not
            // saved: the one in its slot carries on.
            out.cook_time = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(be, "BrewTime").value_or(0), 0, 400));
            out.lit_time = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(be, "Fuel").value_or(0), 0, 127));
            out.cook_total = out.slots[3].item;
        } else if (id == "minecraft:crafter" && expect(BlockType::crafter)) {
            out = {BlockType::crafter, 0, std::vector<contracts::ItemStack>(9), 0};
            read_items(be, out, "crafter");
            // Its disabled slots and crafting ticks; `triggered` is the block state's.
            if (const auto* disabled = be.find("disabled_slots"); disabled && disabled->type() == TagType::int_array)
                for (const auto slot : disabled->array())
                    if (slot >= 0 && slot < 9) out.disabled = static_cast<std::uint16_t>(out.disabled | 1u << slot);
            out.crafting_ticks = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(be, "crafting_ticks_remaining").value_or(0), 0, 6));
        } else if (id == "minecraft:comparator" && expect(BlockType::comparator)) {
            out = {BlockType::comparator, 0, {}, 0};
            const auto value = integer(be, "OutputSignal").value_or(0);
            const bool wide = bundle_.rules && bundle_.rules->id == contracts::portal_rules;
            out.signal = static_cast<std::int32_t>(wide ? std::clamp<std::int64_t>(value, INT32_MIN, INT32_MAX)
                                                       : std::clamp<std::int64_t>(value, 0, 15));
        } else if (id == "minecraft:daylight_detector" && expect(BlockType::daylight_detector)) {
            out = {BlockType::daylight_detector, 0, {}, 0};
        } else if (id == "minecraft:piston" && expect(BlockType::moving_piston)) {
            out = {BlockType::moving_piston, 0, {}, 0};
            const auto* moved = child(be, "blockState", TagType::compound);
            const auto moving = moved ? content_.block(notation_of(*moved)) : std::nullopt;
            const auto facing = integer(be, "facing");
            const auto progress = real(be, "progress").value_or(0.0);
            if (!moving || !facing || *facing < 0 || *facing > 5) {
                unsupported(moved ? "moving block " + text(*moved, "Name").value_or("?") : "moving piston without a block");
                return {};
            }
            const auto ticks = std::clamp(std::lround(progress / 0.5), 0L, 2L);
            if (std::abs(progress - static_cast<double>(ticks) * 0.5) > 1e-6) ++approximated_;
            out.moving = moving->raw();
            out.progress = static_cast<std::uint8_t>(ticks);
            out.motion = gameplay::Motion{static_cast<contracts::Direction>(*facing), integer(be, "extending").value_or(0) != 0,
                                          integer(be, "source").value_or(0) != 0}
                             .pack();
        } else {
            // Either an unsupported kind, or the block it belongs to is another.
            unsupported("block entity " + id, 1, block ? "at a block " + content_.block_name(*block) : "without its block");
            return {};
        }
        out.components = components;
        if (!block_entities_.emplace(pos, std::move(out)).second) return std::unexpected(std::format("{}: duplicate block entity", where));
        ++report().block_entities;
        return {};
    }

    std::expected<void, std::string> read_tick(ChunkPos chunk, const Tag& t, bool fluid, const std::string& where,
                                               std::map<BlockPos, std::string>& registry_targets) {
        const auto id = text(t, "i").value_or("");
        const auto position = saved_position(t);
        const auto delay = integer(t, "t");
        if (!position || !delay) return std::unexpected(std::format("{}: malformed scheduled tick position or delay", where));
        const auto pos = *position;
        if (contracts::chunk_of(pos) != chunk) return std::unexpected(std::format("{}: scheduled tick outside its chunk", where));
        std::optional<BlockType> type;
        std::uint32_t target_id{};
        // Preserve the name on disk independently of the current cell.
        // Historical saves still use the waterlogged block as the key.
        if (fluid) {
            type = id == "minecraft:water" || id == "minecraft:flowing_water" ? std::optional(BlockType::water)
                 : id == "minecraft:lava" || id == "minecraft:flowing_lava"   ? std::optional(BlockType::other)
                                                                              : std::nullopt;
            if (type && options_.read_tick_targets) {
                if (*type == BlockType::water)
                    target_id = id == "minecraft:water" ? gameplay::fluid_ticks::water : gameplay::fluid_ticks::flowing_water;
                else
                    target_id = id == "minecraft:lava" ? gameplay::fluid_ticks::lava : gameplay::fluid_ticks::flowing_lava;
            } else if (const auto here = block_at(pos); type == BlockType::water && here && gameplay::waterlogged_block(*here)) {
                type = here->type();
            }
        }
        else if (const auto state = content_.tick_state(id)) {
            if (!state->is(BlockType::other)) type = state->type();
            else if (options_.read_tick_targets) {
                const auto key = gameplay::registry_tick_target(*state);
                if (key && gameplay::valid_tick_target(bundle_, contracts::TickList::block, {pos, BlockType::other, 0, 0, 0, key})) {
                    type = BlockType::other;
                    target_id = key;
                }
            } else if (gameplay::block_ticks_scheduled(*state) ||
                       gameplay::valid_tick_target(bundle_, contracts::TickList::block,
                                                   {pos, BlockType::other, 0, 0, 0, gameplay::registry_tick_target(*state)}))
                type = BlockType::other;
        }
        if (!type) {
            unsupported(std::format("scheduled tick of {}", id));
            return {};
        }
        const bool leaves = !fluid && *type == BlockType::other && id.ends_with("_leaves");
        if (!fluid && *type == BlockType::other && !target_id) {
            // Historical records have only one coarse registry slot.
            auto target = registry_targets.find(pos);
            if (target == registry_targets.end()) {
                if (const auto here = block_at(pos); here && here->is(BlockType::other))
                    target = registry_targets.emplace(pos, content_.block_name(*here)).first;
                else if (!leaves)
                    // Preserve the single inert tick of older registry targets.
                    // A leaf check needs the species at this cell to survive export.
                    target = registry_targets.emplace(pos, id).first;
            }
            if (target == registry_targets.end() || target->second != id) {
                unsupported(std::format("stale scheduled tick of {}", id));
                return {};
            }
        }
        if (leaves || target_id) {
            if (!bundle_.shape(dimension_).contains_y(pos.y)) return std::unexpected(std::format("{}: scheduled target outside the world", where));
            const auto priority = integer(t, "p");
            if (!std::in_range<std::int32_t>(*delay) || *delay < -static_cast<std::int64_t>(time_) ||
                (t.find("p") && (!priority || !std::in_range<std::int8_t>(*priority))))
                return std::unexpected(std::format("{}: invalid scheduled {} delay or priority", where, fluid ? "fluid" : leaves ? "leaf" : "registry"));
            const auto list = fluid ? contracts::TickList::fluid : contracts::TickList::block;
            if (tick_keys_.contains({static_cast<int>(list), pos, *type, target_id})) {
                unsupported(std::format("duplicate scheduled tick of {}", id));
                return {};
            }
        }
        const auto due = *delay < 0 ? static_cast<contracts::Tick>(std::max<std::int64_t>(0, static_cast<std::int64_t>(time_) + *delay))
                                    : time_ + static_cast<contracts::Tick>(*delay);
        WorldDump::PendingTick p{fluid ? contracts::TickList::fluid : contracts::TickList::block,
                                 {pos, *type, due,
                                  static_cast<std::int8_t>(std::clamp<std::int64_t>(integer(t, "p").value_or(0), -128, 127)),
                                  next_suborder_++, target_id}};
        if (!tick_keys_.insert({static_cast<int>(p.list), pos, *type, target_id}).second) return {};
        result_.state.level(dimension_).ticks.push_back(p);
        ++report().scheduled_ticks;
        return {};
    }

    // An entity record, and the one that carries it.
    struct Record {
        const Tag* tag{};
        std::optional<entity::Uuid> carrier{};
    };
    // Who holds an identity. A level has it once; a player's shoulder has none.
    struct Origin {
        std::string place;
        std::optional<contracts::DimensionId> level{};
    };
    std::expected<entity::Uuid, std::string> new_identity(const std::string& origin) {
        const auto fresh = entity::birth_identity(*options_.entity_namespace, contracts::EntityId{++renamed_}, [&](entity::Uuid key) {
            return origins_.contains(key) || players_.contains(key);
        });
        if (!fresh) return std::unexpected(fresh.error());
        origins_.emplace(fresh->uuid, Origin{origin, dimension_});
        return fresh->uuid;
    }
    // What a player carries stays with them, and has to differ from the rest.
    std::expected<void, std::string> settle_carried(gameplay::PlayerInventory& player) {
        const auto owner = "player " + contracts::uuid_text(player.player.hi, player.player.lo);
        const At at(*this, owner);
        const auto settle = [&](entity::Uuid& uuid, const char* what) -> std::expected<void, std::string> {
            if (uuid != entity::Uuid{} && !players_.contains(uuid) &&
                origins_.emplace(uuid, Origin{owner, std::nullopt}).second) return {};
            const auto fresh = new_identity(owner);
            if (!fresh) return std::unexpected(fresh.error());
            uuid = *fresh;
            unsupported("entity identity", 1, std::format("{} with a UUID in use; a new one was given", what));
            return {};
        };
        for (auto& bird : player.shoulders)
            if (auto ok = settle(bird.uuid, "a parrot on a shoulder"); !ok) return ok;
        for (auto& pearl : player.pearls)
            if (auto ok = settle(pearl.uuid, "a thrown pearl"); !ok) return ok;
        return {};
    }

    // The records of the Overworld wait in the same lists for finish_level.
    // A refused vehicle leaves nothing behind for the next player.
    std::expected<void, std::string> read_vehicle(gameplay::PlayerInventory& player, const Tag& root) {
        auto bodies = std::exchange(entities_, {});
        auto links = std::exchange(passenger_links_, {});
        claimed_.emplace();
        auto ok = read_root_boat(player, root);
        entities_ = std::move(bodies);
        passenger_links_ = std::move(links);
        if (!ok)
            for (const auto& uuid : *claimed_) origins_.erase(uuid);
        claimed_.reset();
        return ok;
    }

    std::expected<void, std::string> read_root_boat(gameplay::PlayerInventory& player, const Tag& root) {
        const auto* hull = child(root, "Entity", TagType::compound);
        const auto anchor = source_uuid(root, "Attach");
        if (root.type() != TagType::compound || root.keys().size() != 2 || !player.avatar ||
            !hull || !anchor || !options_.entity_namespace || !bundle_.rules ||
            bundle_.rules->id != contracts::portal_rules || !source_uuid(*hull) ||
            !entities_.empty() || !passenger_links_.empty())
            return std::unexpected("invalid RootVehicle attachment");
        // A player beside other riders is on none of the seats in the file.
        const auto bodies = [](const auto& self, const Tag& body) -> std::size_t {
            std::size_t count = 1;
            if (const auto* riders = child(body, "Passengers", TagType::list))
                for (const auto& rider : riders->items()) count += self(self, rider);
            return count;
        };
        const auto count = bodies(bodies, *hull);
        if (count > gameplay::RiderList::most) return std::unexpected("too many RootVehicle passengers");

        // The private attachment does not require a terrain file. Reuse
        // the ordinary entity reader without adding a level or a ticket.
        const auto column = contracts::chunk_of(contracts::block_of(player.avatar->position));
        StoredChunk input{column, Tag::compound()};
        auto list = Tag::list(TagType::compound);
        list.push(*hull);
        input.root.set("DataVersion", Tag::int_(bundle_.data_version));
        input.root.set("Entities", std::move(list));
        const auto prior = dimension_;
        dimension_ = player.avatar->dimension;
        auto ok = read_entities(input, true);
        dimension_ = prior;
        if (!ok) return ok;
        if (entities_.size() != count || passenger_links_.size() + 1 != count)
            return std::unexpected("unsupported RootVehicle record");
        auto& group = player.saved_boat;
        group = std::exchange(entities_, {});
        for (std::size_t index = 0; index != group.size(); ++index) group[index].id = {index + 1};
        const auto direct = std::ranges::find(group, *anchor, &gameplay::Entity::uuid);
        if (direct == group.end()) return std::unexpected("inconsistent RootVehicle passenger");
        // The file does not tell the seats apart. A player who returns
        // sits in front, whoever was first (storage/vehicle_return).
        if (direct->is_vehicle() && (direct->kind == gameplay::EntityKind::boat ||
                                     direct->minecart().load.type() == gameplay::CartType::passenger))
            direct->vehicle_ride().edit().seats[0].player = player.player;
        else if (const bool tame = [&] {
                     if (!gameplay::detail::mounts::rideable(direct->kind) || !gameplay::detail::mounts::adult(*direct)) return false;
                     return std::ranges::none_of(passenger_links_, [&](const auto& link) { return link.first == *anchor; });
                 }(); tame) gameplay::detail::mounts::set_driver(*direct, player.player);
        else direct->aboard.edit().seats.push_back({.player = player.player});
        join_riders(group);
        // In the order of a walk over the stack, as it is parked.
        const auto find = [&](contracts::EntityId id) { return id.value && id.value <= group.size() ? &group[id.value - 1] : nullptr; };
        std::vector<gameplay::Entity> ordered;
        for (const auto* body : gameplay::detail::stacks::walk(group.front(), find)) ordered.push_back(*body);
        if (ordered.size() != group.size()) return std::unexpected("inconsistent RootVehicle passenger");
        gameplay::detail::boats::number_stack(ordered);
        group = std::move(ordered);
        for (auto& body : group) body.position.x = group[0].position.x, body.position.z = group[0].position.z;
        if (!gameplay::detail::boats::valid_parked(player)) return std::unexpected("invalid RootVehicle pose");
        return {};
    }

    // Seats every rider that was read on what carries it. The carriers come
    // first and the riders of each in the order of the file, so one that
    // could not be read leaves the others as they were.
    void join_riders(std::vector<gameplay::Entity>& bodies) {
        std::map<entity::Uuid, gameplay::Entity*> by_uuid;
        for (auto& e : bodies) by_uuid.emplace(e.uuid, &e);
        std::map<entity::Uuid, std::size_t> levels;
        for (const auto& [below, above] : std::exchange(passenger_links_, {})) {
            const auto carrier = by_uuid.find(below), passenger = by_uuid.find(above);
            if (passenger == by_uuid.end()) continue; // named where it was read
            auto& rider = *passenger->second;
            const At at(*this, in_level(std::format("at {:.1f} {:.1f} {:.1f}", rider.position.x, rider.position.y, rider.position.z)));
            const auto level = levels.contains(below) ? levels.at(below) + 1 : 1;
            bool joined{};
            if (carrier != by_uuid.end() && level <= gameplay::RiderList::deepest) {
                const auto own = rider.position;
                centre_rider(*carrier->second, rider);
                joined = seat(*carrier->second, rider);
                if (!joined) {
                    rider.position = own;
                    joined = stack(*carrier->second, rider);
                }
            }
            if (joined) levels[above] = level;
            else unsupported("entity passengers", 1, "set down beside the carrier");
        }
    }

    // A seat of a boat lies up to a block off its middle; its next turn takes
    // the rider back there.
    static void centre_rider(const gameplay::Entity& hull, gameplay::Entity& rider) {
        if (hull.kind != gameplay::EntityKind::boat || std::abs(rider.position.x - hull.position.x) > 1. ||
            std::abs(rider.position.z - hull.position.z) > 1.) return;
        rider.position.x = hull.position.x;
        rider.position.z = hull.position.z;
    }

    std::expected<void, std::string> read_entities(const StoredChunk& c, bool attachment = false) {
        const At column(*this, column_place(c.pos));
        const auto version = integer(c.root, "DataVersion");
        const auto* list = child(c.root, "Entities", TagType::list);
        if (!list || list->items().empty()) return {};
        const auto region = terrain_slots_.find({c.pos.x >> 5, c.pos.z >> 5});
        const bool absent = region == terrain_slots_.end() || !region->second.test(slot(c.pos));
        if (!attachment && absent && ++counted_chunks_ > options_.max_chunks)
            return stop(std::format("more than {} chunks", options_.max_chunks));
        if (version != bundle_.data_version) {
            unsupported(std::format("entity chunk of DataVersion {}", version ? std::to_string(*version) : "none"));
            return {};
        }
        // Passenger NBT is nested under the hull. Read it through the
        // same strict actor codecs and resolve seats only after filtering.
        std::deque<Tag> changed; // records read with a correction
        std::vector<Record> entries;
        for (const auto& raw : list->items()) entries.push_back({&raw});
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto* raw = entries[i].tag;
            const auto carrier = entries[i].carrier;
            const auto id = text(*raw, "id").value_or("without an id");
            const auto name = subject(*raw);
            const At at(*this, in_level("at " + standing(*raw)), id + (name.empty() ? "" : " " + name));
            if (raw->type() != TagType::compound) {
                unsupported("malformed entity");
                continue;
            }
            auto uuid = source_uuid(*raw);
            if (options_.entity_namespace) {
                // Resolve identity on the original NBT element, before
                // filtering content or assigning fresh logical ids.
                const auto origin = std::format("chunk ({},{}) entry {}", c.pos.x, c.pos.z, i);
                std::string why;
                bool second = false;
                if (!uuid) why = origin + ": missing or malformed UUID";
                else if (*uuid == entity::Uuid{}) why = origin + ": zero UUID";
                else if (players_.contains(*uuid)) why = origin + ": the UUID of a player";
                else if (const auto [it, inserted] = origins_.emplace(*uuid, Origin{origin, dimension_}); !inserted) {
                    why = std::format("duplicate UUID in {} and {}", it->second.place, origin);
                    second = it->second.level == dimension_;
                } else if (claimed_) claimed_->push_back(*uuid);
                if (!why.empty() && attachment) return std::unexpected(why);
                if (second) {
                    // The official servers add one entity of a UUID to a level.
                    // Those that it carries come without it.
                    unsupported("entity identity", 1, why + "; the second is left out");
                    if (const auto* riders = child(*raw, "Passengers", TagType::list); riders && !riders->items().empty()) {
                        for (const auto& rider : riders->items()) entries.push_back({&rider});
                        unsupported("entity passengers", riders->items().size(), "set down beside " + id);
                    }
                    continue;
                }
                if (!why.empty()) {
                    const auto fresh = new_identity(origin);
                    if (!fresh) return stop(fresh.error());
                    uuid = *fresh;
                    changed.push_back(*raw);
                    const auto word = [](std::uint64_t v) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(v)); };
                    changed.back().set("UUID", Tag::int_array({word(uuid->high >> 32), word(uuid->high), word(uuid->low >> 32), word(uuid->low)}));
                    raw = &changed.back();
                    unsupported("entity identity", 1, why + "; a new one was given");
                }
            }
            const auto body = entities_.size();
            if (auto ok = keep_entity(c, *raw, uuid, attachment, absent, entries, changed); !ok) return ok;
            // Linked by the identity that the rider has here.
            if (carrier && entities_.size() > body) passenger_links_.emplace_back(*carrier, entities_[body].uuid);
        }
        return {};
    }

    // A chance to drop what a mob does not wear says nothing. 1.21.8 writes one
    // for every slot of a mob that it takes over from an older world.
    static std::optional<Tag> without_idle_chances(const Tag& actor) {
        const auto* chances = child(actor, "drop_chances", TagType::compound);
        if (!chances) return {};
        const auto id = text(actor, "id").value_or("");
        if (undead::kind(id) || id == "minecraft:zombie_villager") return {};
        const auto* worn = child(actor, "equipment", TagType::compound);
        auto rest = Tag::compound();
        // The upgrade writes zero for empty legacy slots. No other
        // value or slot can be assumed to be an unused default.
        constexpr std::string_view slots[]{"mainhand", "offhand", "feet", "legs", "chest", "head"};
        for (std::size_t i = 0; i < chances->keys().size(); ++i) {
            const auto& key = chances->keys()[i];
            const auto& value = chances->items()[i];
            if ((worn && worn->find(key)) || !std::ranges::contains(slots, key) || value != Tag::float_(0.f))
                rest.set(key, value);
        }
        if (rest.keys().size() == chances->keys().size() && !rest.keys().empty()) return {};
        auto out = Tag::compound();
        for (std::size_t i = 0; i < actor.keys().size(); ++i)
            if (actor.keys()[i] != "drop_chances") out.set(actor.keys()[i], actor.items()[i]);
        if (!rest.keys().empty()) out.set("drop_chances", std::move(rest));
        return out;
    }

    // Keep a complete body when a legacy counter or a small group
    // of related fields is unrepresentable. The ordinary reader still
    // has to accept the entire record before any substitution is used.
    static std::optional<Tag> repair_actor(const Tag& record, std::string_view id, int protocol,
                                            std::vector<std::string>& fields) {
        if (id == "minecraft:zombie") return undead::repair_zombie(record, protocol, fields);
        if (id == "minecraft:arrow" && record.find("Owner") && integer(record, "pickup") == 1 &&
            integer(record, "inGround") == 1 && record.find("inBlockState")) {
            // The recorded embedded bow shot has a piercing level and
            // custom damage. Neither fits a collectible player bow shot.
            const auto* weapon = child(record, "weapon", TagType::compound);
            const auto* pierce = child(record, "PierceLevel", TagType::byte_);
            const auto* damage = child(record, "damage", TagType::double_);
            if (!weapon || text(*weapon, "id") != "minecraft:bow" || !pierce || !damage ||
                !std::isfinite(damage->real()) || damage->real() < 0) return {};
            auto bolt = record;
            if (pierce->integer()) {
                fields.push_back(std::format("field PierceLevel ({} read as 0)", pierce->integer()));
                bolt.set("PierceLevel", Tag::byte(0));
            }
            if (damage->real() != 2.) {
                fields.push_back(std::format("field damage ({} read as 2)", damage->real()));
                bolt.set("damage", Tag::double_(2.));
            }
            if (fields.empty()) return {};
            return bolt;
        }
        if (id == "minecraft:spawner_minecart") return without_spawn_gear(record, fields);
        if (id == "minecraft:chest_minecart" && record.find("DisplayState")) {
            auto cart = Tag::compound();
            for (std::size_t i = 0; i < record.keys().size(); ++i) {
                const auto& key = record.keys()[i];
                if (key == "CustomDisplayTile" || key == "DisplayState" || key == "DisplayOffset")
                    fields.push_back("field " + key);
                else cart.set(key, record.items()[i]);
            }
            return cart;
        }
        const bool legacy = protocol == 769;
        const bool crystal = id == "minecraft:end_crystal";
        const bool resident = id == "minecraft:villager";
        const bool animal = id == "minecraft:pig" || id == "minecraft:horse" || id == "minecraft:strider";
        if (record.keys().size() > 80 || (!crystal && !resident && !animal && id != "minecraft:chicken")) return {};

        // A sleeping resident needs a home. The three coordinates form
        // one field in the newer release and must be handled together.
        const bool bed = legacy && resident && record.find("SleepingX") && record.find("SleepingY") && record.find("SleepingZ");
        auto out = Tag::compound();
        for (std::size_t i = 0; i < record.keys().size(); ++i) {
            const auto& key = record.keys()[i];
            if (bed && (key == "SleepingX" || key == "SleepingY" || key == "SleepingZ")) continue;
            out.set(key, record.items()[i]);
        }
        if (bed) fields.emplace_back("field SleepingX/Y/Z");
        // The upgraded world retains Fire = -1 on already active mobs.
        const auto* fire = record.find("Fire");
        const auto idle = Tag::short_(legacy && crystal ? -1 : 0);
        if (fire && ((crystal && *fire == Tag::short_(legacy ? 0 : -1)) ||
                     ((!legacy || id == "minecraft:pig") && (resident || animal) && *fire == Tag::short_(-1)))) {
            out.set("Fire", idle);
            fields.push_back(std::format("field Fire ({} read as {})", fire->integer(), idle.integer()));
        }
        if (id == "minecraft:chicken" && integer(record, "IsChickenJockey") == 1) {
            out.set("IsChickenJockey", Tag::boolean(false));
            fields.emplace_back("field IsChickenJockey");
        }
        if (legacy && (id == "minecraft:pig" || resident))
            for (const auto& [key, size] : {std::pair{"HandDropChances", 2U}, {"ArmorDropChances", 4U}}) {
                const auto* list = child(record, key, TagType::list);
                if (!list || list->items().size() != size ||
                    !std::ranges::all_of(list->items(), [](const Tag& t) { return t == Tag::float_(.085f); })) continue;
                auto& zeros = out.set(key, Tag::list(TagType::float_));
                for (unsigned i = 0; i < size; ++i) zeros.push(Tag::float_(0.f));
                fields.push_back(std::string("field ") + key);
            }
        if (fields.empty()) return {};
        return out;
    }

    // Read one actor. When its codec refuses the record, read it again without
    // what is known to be in the way, and name that.
    std::expected<void, std::string> keep_entity(const StoredChunk& c, const Tag& source, std::optional<entity::Uuid> uuid,
                                                 bool attachment, bool absent, std::vector<Record>& entries,
                                                 std::deque<Tag>& changed) {
        const auto attempt = [&](const Tag& record, std::vector<ImportLoss>& found, std::string& why) {
            const auto bodies = entities_.size(), waiting = entries.size();
            auto* outer = std::exchange(trial_, &found);
            auto ok = read_entity(c, record, uuid, attachment, absent, entries);
            trial_ = outer;
            if (ok && entities_.size() > bodies) return true;
            if (!ok) why = ok.error();
            entities_.erase(entities_.begin() + static_cast<std::ptrdiff_t>(bodies), entities_.end());
            entries.resize(waiting);
            if (uuid) raiding_witches_.erase(*uuid);
            return false;
        };
        const auto* read = &source;
        std::vector<ImportLoss> found;
        std::string why;
        const auto queued = entries.size();
        bool kept = attempt(source, found, why);
        if (!kept && !stopped_)
            if (auto plain = without_idle_chances(source)) {
                // Passengers are read from the record that names them.
                changed.push_back(std::move(*plain));
                std::vector<ImportLoss> second;
                std::string reason;
                read = &changed.back();
                kept = attempt(*read, second, reason);
                found = std::move(second);
                why = std::move(reason);
            }
        const auto& raw = *read;
        const auto commit = [&](const std::vector<ImportLoss>& found) {
            for (const auto& loss : found) unsupported(loss.kind, loss.count, loss.detail);
        };
        const auto id = text(raw, "id").value_or("");
        const auto* riders = child(raw, "Passengers", TagType::list);
        const bool carries = riders && !riders->items().empty();
        if (kept && (!carries || entries.size() > queued)) {
            commit(found);
            return {};
        }
        const auto refused = [&]() -> std::expected<void, std::string> {
            return std::unexpected(!why.empty() ? why : found.empty() ? "unsupported " + id : found.front().kind);
        };
        if (stopped_ || (attachment && !kept && !carries)) return refused();

        const auto without = [](const Tag& record, std::string_view field) {
            auto out = Tag::compound();
            for (std::size_t i = 0; i < record.keys().size(); ++i)
                if (record.keys()[i] != field) out.set(record.keys()[i], record.items()[i]);
            return out;
        };
        // Passengers without a seat of the kind sit on the body all the same.
        const auto unseat = [&] {
            if (!carries) return;
            for (const auto& rider : riders->items()) entries.push_back({&rider, uuid});
            if (!uuid) unsupported("entity passengers", riders->items().size(), "set down beside " + (id.empty() ? "the carrier" : id));
        };
        if (kept) {
            // Its body is here, but its codec left the passengers out.
            for (const auto& loss : found)
                if (loss.kind != "entity passengers") unsupported(loss.kind, loss.count, loss.detail);
            unseat();
            return {};
        }
        std::vector<ImportLoss> again;
        std::string ignored;
        auto record = raw;
        if (carries) {
            record = without(raw, "Passengers");
            if (attempt(record, again, ignored)) {
                commit(again);
                unseat();
                return {};
            }
        }
        if (attachment) return refused();
        // The default policy imports nothing. Say only what stands in the way.
        const bool strict = options_.unsupported == Unsupported::reject;
        const auto refuse = [&](const std::string& cause) {
            for (const auto& loss : found) unsupported(loss.kind, loss.count, loss.detail.empty() ? cause : loss.detail);
            if (found.empty()) unsupported("entity " + (id.empty() ? "without an id" : id), 1, why.empty() ? cause : why);
        };
        std::vector<std::string> lost;
        const auto clean = content_.repaired_items(record, lost);
        if (clean && !lost.empty()) {
            again.clear();
            if (attempt(*clean, again, ignored)) {
                if (strict) {
                    refuse(lost.front());
                    return {};
                }
                for (const auto& part : lost) unsupported(part);
                commit(again);
                unseat();
                return {};
            }
            record = *clean;
        }
        if (!strict) {
            std::vector<std::string> fields;
            const auto fixed = repair_actor(record, id, bundle_.protocol, fields);
            again.clear();
            if (fixed && attempt(*fixed, again, ignored)) {
                for (const auto& part : lost) unsupported(part);
                for (const auto& field : fields) unsupported(id + " " + field);
                commit(again);
                unseat();
                return {};
            }
        }
        // Each try copies and reads the whole record. A mob of the releases
        // has fewer than 80 fields.
        constexpr std::size_t most_fields = 128;
        const bool living = livestock::kind(id) || fish::kind(id) || hostile_living::kind(id) || village::kind(id) ||
                            undead::kind(id) || equipped::kind(id);
        if (living && imported_.contains(c.pos) && record.keys().size() <= most_fields)
            for (const auto& field : record.keys()) {
                // Whose it is and what it carries are not details to drop.
                if (field == "id" || field == "UUID" || field == "Pos" || field == "Owner") continue;
                again.clear();
                if (!attempt(without(record, field), again, ignored)) continue;
                if (strict) {
                    refuse("its field " + field);
                    return {};
                }
                for (const auto& part : lost) unsupported(part);
                unsupported(std::format("{} field {}", id, field));
                commit(again);
                unseat();
                return {};
            }
        if (!strict && id == "minecraft:item" && !lost.empty())
            for (const auto& part : lost) unsupported(part);
        else refuse({});
        unseat();
        return {};
    }

    std::expected<void, std::string> read_entity(const StoredChunk& c, const Tag& raw, std::optional<entity::Uuid> uuid,
                                                 bool attachment, bool absent, std::vector<Record>& entries) {
        {
            gameplay::Entity out;
            if (options_.entity_namespace) out.uuid = *uuid;
            const auto id = text(raw, "id").value_or("");
            // Each actor codec still verifies its own canonical body.
            // Factor the common nonzero cooldown out before that check.
            std::optional<Tag> normalized;
            if (id != "minecraft:item" && options_.entity_namespace && bundle_.rules &&
                bundle_.rules->id == contracts::portal_rules) {
                if (const auto* wait = raw.find("PortalCooldown")) {
                    if (wait->type() != TagType::int_ || wait->integer() < 0 || wait->integer() > 300) {
                        unsupported("invalid portal cooldown on " + id);
                        return {};
                    }
                    if (wait->integer()) {
                        out.gateway_wait = static_cast<std::uint16_t>(wait->integer());
                        normalized = raw;
                        normalized->set("PortalCooldown", Tag::int_(0));
                    }
                }
            }
            // Command tags on a kind whose codec has no place for them.
            struct Labels {
                std::vector<gameplay::Entity>& entities;
                std::size_t before{entities.size()};
                gameplay::EntityTags tags{};
                ~Labels() {
                    if (!tags.values().empty() && entities.size() > before) entities[before].labels = std::move(tags);
                }
            } labels{entities_};
            if (raw.find("Tags") && bundle_.rules && bundle_.rules->id == contracts::portal_rules && plain_tag_kind(id)) {
                auto tags = read_entity_tags(*raw.find("Tags"));
                if (!tags) {
                    unsupported("tags on " + id);
                    return {};
                }
                labels.tags = std::move(*tags);
                auto bare = Tag::compound();
                const auto& source = normalized ? *normalized : raw;
                for (std::size_t field = 0; field < source.keys().size(); ++field)
                    if (source.keys()[field] != "Tags") bare.set(source.keys()[field], source.items()[field]);
                normalized = std::move(bare);
            }
            struct Extras {
                std::vector<gameplay::Entity>& entities;
                std::size_t before{entities.size()};
                std::uint8_t flags{};
                ~Extras() {
                    if (flags && entities.size() > before) entities[before].extras.edit().flags = flags;
                }
            } extras{entities_};
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules)
                if (const auto kept = extra_flags(id))
                    for (const auto& [name, flag] : extra_fields) {
                        const auto* value = (kept & flag) ? raw.find(name) : nullptr;
                        if (!value || value->type() != TagType::byte_ || (!value->integer() && name == "Invulnerable")) continue;
                        if (value->integer()) extras.flags |= flag;
                        auto bare = Tag::compound();
                        const auto& source = normalized ? *normalized : raw;
                        for (std::size_t field = 0; field < source.keys().size(); ++field)
                            if (source.keys()[field] != name) bare.set(source.keys()[field], source.items()[field]);
                            else if (name == "Invulnerable") bare.set(source.keys()[field], Tag::boolean(false));
                        normalized = std::move(bare);
                    }
            const auto& e = normalized ? *normalized : raw;
            if (id == "minecraft:ender_dragon") {
                const contracts::EntityId local{result_.state.next_entity_id + entities_.size()};
                auto marker = locator::read(e, bundle_.protocol, false);
                if (marker && options_.entity_namespace && imported_.contains(c.pos) &&
                    read_dragon(marker->body(e), out, local, c.pos, bundle_, dimension_)) {
                    if (marker->settings.active()) out.locator.edit() = std::move(marker->settings);
                    out.last_tick = time_;
                    entities_.push_back(std::move(out));
                } else unsupported("entity " + id);
                return {};
            }
            if (id == "minecraft:end_crystal") {
                const contracts::EntityId local{result_.state.next_entity_id + entities_.size()};
                if (options_.entity_namespace && imported_.contains(c.pos) &&
                    read_crystal(e, out, local, c.pos, bundle_, dimension_)) {
                    out.last_tick = time_;
                    entities_.push_back(std::move(out));
                } else unsupported("entity " + id);
                return {};
            }
            const bool bolt = id == "minecraft:spectral_arrow" ||
                (id == "minecraft:arrow" && (e.find("weapon") || e.find("HasBeenShot") || e.find("Tags")));
            const bool trident = id == "minecraft:trident";
            const bool throwable = projectiles::extended_throw(e);
            const bool directional = id == "minecraft:fireball" || id == "minecraft:small_fireball" ||
                                     id == "minecraft:wind_charge" || id == "minecraft:breeze_wind_charge" ||
                                     id == "minecraft:llama_spit" || id == "minecraft:wither_skull" ||
                                     id == "minecraft:shulker_bullet" ||
                                     id == "minecraft:dragon_fireball" || id == "minecraft:area_effect_cloud" ||
                                     id == "minecraft:eye_of_ender" || id == "minecraft:ominous_item_spawner" || id == "minecraft:evoker_fangs" ||
                                     id == "minecraft:item_frame" || id == "minecraft:glow_item_frame" ||
                                     id == "minecraft:painting" || contracts::exhibit_type(id).has_value();
            if (bolt || trident || throwable || directional || id == "minecraft:firework_rocket") {
                if (options_.entity_namespace && imported_.contains(c.pos)) {
                    const contracts::EntityId local{result_.state.next_entity_id + entities_.size()};
                    if (auto body = projectiles::read(e, out.uuid, source_uuid(e, "Owner"), local, c.pos,
                                                      bundle_, dimension_, projectile_stacks(content_), true, options_.known_player)) {
                        body->gateway_wait = out.gateway_wait;
                        body->last_tick = time_;
                        entities_.push_back(std::move(*body));
                        return {};
                    }
                }
                if (directional) {
                    unsupported("entity " + id);
                    return {};
                }
                unsupported(bolt ? "owned or customized arrow" : trident ? "unsupported trident" :
                            throwable ? "unsupported throwable" : "unsupported firework rocket");
                return {};
            }
            const auto aquatic = fish::kind(id);
            const auto monster = hostile_living::kind(id);
            const auto resident = village::kind(id);
            const auto corpse = undead::kind(id);
            const auto equipped_type = equipped::kind(id);
            if (const auto species = equipped_type ? equipped_type : resident ? resident : corpse ? corpse : monster ? monster :
                                     aquatic ? aquatic : livestock::kind(id)) {
                std::string_view cause = !attachment && !imported_.contains(c.pos) ? "its chunk is not in the imported world" :
                                                                                     "name or namespace";
                // Account for the entire unsupported actor exactly once.
                // Filtering an earlier record must not skip the next ID.
                if (options_.entity_namespace && (attachment || imported_.contains(c.pos))) {
                    const contracts::EntityId local{result_.state.next_entity_id + entities_.size()};
                    const auto body = [&](const Tag& tag) {
                        if (equipped_type) return equipped::read(tag, *species, out.uuid, local, c.pos, bundle_,
                                                                   dimension_, living_stacks(content_), cause);
                        if (corpse) return undead::read(tag, *species, out.uuid, local, c.pos, bundle_, dimension_,
                                                        living_stacks(content_), cause);
                        if (resident) return village::read(tag, *species, out.uuid, local, c.pos, bundle_, dimension_,
                                                           living_stacks(content_), cause);
                        if (monster) return hostile_living::read(tag, *species, out.uuid, local, c.pos, bundle_, dimension_, cause);
                        if (aquatic) return fish::read(tag, *species, out.uuid, local, c.pos, bundle_, dimension_, cause);
                        return livestock::read(tag, *species, out.uuid, local, c.pos, bundle_, dimension_, living_stacks(content_));
                    };
                    // Keep the passenger in the original region list. A
                    // pointer into the normalized cooldown copy would not
                    // survive the next iteration.
                    std::optional<Tag> carrier;
                    const Tag* passenger{};
                    std::optional<entity::Uuid> rider_uuid;
                    if ((id == "minecraft:skeleton_horse" || id == "minecraft:ravager") && raw.find("Passengers")) {
                        const auto* seats = child(raw, "Passengers", TagType::list);
                        if (!seats || seats->element() != TagType::compound || seats->items().size() != 1)
                            return std::unexpected("invalid creature seats");
                        passenger = &seats->items().front();
                        rider_uuid = source_uuid(*passenger);
                        const auto name = text(*passenger, "id").value_or("");
                        const bool beast = id == "minecraft:ravager";
                        const auto rider_type = beast ? equipped::kind(name) : undead::kind(name);
                        if (!rider_uuid || !rider_type || passenger->find("Passengers") ||
                            (beast ? !gameplay::raider(*rider_type) || *rider_type == gameplay::EntityKind::ravager :
                                     !gameplay::Entity{*rider_type}.skeleton_family()))
                            return std::unexpected("unsupported creature rider");
                        auto& record = carrier.emplace(Tag::compound());
                        for (std::size_t field = 0; field < e.keys().size(); ++field) {
                            const auto& key = e.keys()[field];
                            if (key != "Passengers") record.set(key, e.items()[field]);
                        }
                    }
                    std::optional<gameplay::Leash> leash;
                    if (e.find("leash")) {
                        leash = read_leash(e, bundle_);
                        if (!leash || leash->holder == out.uuid) {
                            unsupported("invalid leash on " + id);
                            return {};
                        }
                        const bool home = leash->home && id != "minecraft:happy_ghast";
                        const auto& input = carrier ? *carrier : e;
                        auto record = Tag::compound();
                        for (std::size_t field = 0; field < input.keys().size(); ++field) {
                            const auto& name = input.keys()[field];
                            if (name == "leash" || (home && (name == "home_pos" || name == "home_radius"))) continue;
                            record.set(name, input.items()[field]);
                        }
                        carrier = std::move(record);
                    }
                    if (id == "minecraft:witch" && e.find("RaidId")) {
                        const auto* raid = child(e, "RaidId", TagType::int_);
                        const auto* wave = child(e, "Wave", TagType::int_);
                        if (!raid || !wave || raid->integer() <= 0 || wave->integer() <= 0 || wave->integer() > 8)
                            return std::unexpected("invalid raid membership of witch");
                        raiding_witches_.emplace(out.uuid, std::pair{raid->integer(), wave->integer()});
                        const auto& input = carrier ? *carrier : e;
                        auto record = Tag::compound();
                        for (std::size_t field = 0; field < input.keys().size(); ++field) {
                            const auto& name = input.keys()[field];
                            if (name != "RaidId") record.set(name, input.items()[field]);
                        }
                        record.set("Wave", Tag::int_(0));
                        carrier = std::move(record);
                    }
                    const auto& record = carrier ? *carrier : e;
                    auto marker = locator::read(record, bundle_.protocol, false);
                    if (!marker) {
                        unsupported("entity " + id);
                        return {};
                    }
                    const auto whole = [&](const Tag& tag) { return own_attributes::read(tag, *species, bundle_, body); };
                    if (auto animal = read_animal(content_, marker->body(record), whole)) {
                        if (marker->settings.active()) animal->locator.edit() = std::move(marker->settings);
                        if (!animal->supports_locator(bundle_)) {
                            unsupported("unsupported locator on " + id);
                            return {};
                        }
                        if (leash && !animal->set_leash(leash)) {
                            unsupported("unsupported leash on " + id);
                            return {};
                        }
                        if (passenger) entries.push_back({passenger, out.uuid});
                        animal->gateway_wait = out.gateway_wait;
                        animal->last_tick = time_;
                        entities_.push_back(std::move(*animal));
                        return {};
                    }
                }
                if (aquatic || monster || resident || corpse || equipped_type) unsupported(std::format("entity {} ({})", id, cause));
                else unsupported("entity " + id);
                return {};
            }
            const bool falling = id == "minecraft:falling_block";
            const bool tnt = id == "minecraft:tnt";
            const auto cart = cart_data::type(id);
            const bool cart_io = options_.entity_namespace && bundle_.rules && bundle_.rules->id == contracts::portal_rules;
            const bool minecart = id == "minecraft:minecart" ||
                (cart_io && cart != gameplay::CartType::passenger && id == cart_data::id(cart));
            const bool arrow = id == "minecraft:arrow", snowball = id == "minecraft:snowball";
            const bool orb = id == "minecraft:experience_orb";
            const bool cargo = cart_io && std::ranges::find(gameplay::chest_boat_types, id) != gameplay::chest_boat_types.end();
            const auto& hulls = cargo ? gameplay::chest_boat_types : gameplay::boat_types;
            const auto boat = std::ranges::find(hulls, id);
            const bool is_boat = boat != hulls.end();
            if (id != "minecraft:item" && !falling && !tnt && !arrow && !snowball && !minecart && !is_boat && !orb) {
                unsupported("entity " + id);
                return {};
            }
            const auto pos = numbers(e, "Pos", 3);
            const auto motion = numbers(e, "Motion", 3);
            const auto* item = child(e, "Item", TagType::compound);
            const auto* state = child(e, "BlockState", TagType::compound);
            if (!pos || (falling && !state) || (id == "minecraft:item" && !item) || !std::isfinite((*pos)[0]) || !std::isfinite((*pos)[1])
                || !std::isfinite((*pos)[2])) {
                unsupported(falling ? "malformed falling block" : tnt ? "malformed primed TNT" : "malformed item entity");
                return {};
            }
            if (orb) {
                // Its experience (a short), the orbs merged into it and its
                // age (a short); its health as saved (1.21.4 saves 0).
                out.set_kind(gameplay::EntityKind::experience_orb);
                out.orb().experience = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Value").value_or(0), -32768, 32767));
                out.orb().orbs = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Count").value_or(1), 1, INT32_MAX));
                out.orb().age = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Age").value_or(0), -32768, 32767));
                out.orb().health = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Health").value_or(gameplay::item_health), 0, 32767));
            } else if (minecart || is_boat) {
                // Their state before this tick is not saved: a loaded boat
                // has no state before, a minecart no water.
                out.set_kind(minecart ? gameplay::EntityKind::minecart : gameplay::EntityKind::boat);
                if (is_boat) {
                    if (e.find("leash")) {
                        const auto leash = read_leash(e, bundle_);
                        if (!cart_io || !options_.entity_namespace || !leash || leash->home || !out.set_leash(leash)) {
                            unsupported("unsupported boat leash");
                            return {};
                        }
                    }
                    out.boat().variant = static_cast<std::uint8_t>(boat - hulls.begin());
                    if (cart_io && !read_cart(content_, out, e, cargo ? gameplay::CartType::chest :
                                                                     gameplay::CartType::passenger, bundle_)) {
                        unsupported("unsupported boat cargo or fittings");
                        return {};
                    }
                }
                if (minecart && cart_io && !read_cart(content_, out, e, cart, bundle_)) {
                    unsupported("unsupported minecart cargo, cage or display state");
                    return {};
                }
                if (const auto& load = out.vehicle_load(); load && load->loot) {
                    const auto* data = options_.loot_data;
                    if (!data && options_.players) data = options_.players->game;
                    if (!options_.entity_namespace || !gameplay::can_open_vehicle(data, load->loot)) {
                        unsupported("sealed vehicle needs its loot table");
                        return {};
                    }
                }
                // The direction flag belongs to the vehicle, independently of the render angle.
                if (minecart)
                    if (const auto rotation = numbers(e, "Rotation", 2); rotation && std::isfinite((*rotation)[0])) {
                        out.minecart().yaw = std::fmod(static_cast<float>((*rotation)[0]), 360.0f);
                        if (report().experiment && data::selects_experiment(report().experiment->name, "minecart_improvements")) {
                            if (!std::isfinite((*rotation)[1]) || std::abs((*rotation)[1]) > 90.) {
                                unsupported("invalid minecart pitch");
                                return {};
                            }
                            out.minecart().pitch = static_cast<float>((*rotation)[1]);
                        }
                    }
            } else if (arrow || snowball) {
                if (snowball && !plain_snowball(e)) {
                    unsupported("owned or customized snowball");
                    return {};
                }
                if (arrow && !plain_arrow(e)) {
                    unsupported("owned or customized arrow");
                    return {};
                }
                out.set_kind(arrow ? gameplay::EntityKind::arrow : gameplay::EntityKind::snowball);
                if (arrow) {
                    out.arrow().in_ground = integer(e, "inGround").value_or(0) != 0;
                    out.arrow().life = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "life").value_or(0), 0, 32767));
                    out.arrow().fire = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Fire").value_or(0), -32768, 32767));
                    if (out.arrow().fire < 0) out.arrow().fire = 0;
                }
            } else if (tnt) {
                // Primed TNT that looks like another block, or explodes with
                // another power, is not modeled.
                const auto* shown = child(e, "block_state", TagType::compound);
                if (shown && text(*shown, "Name") != "minecraft:tnt") {
                    unsupported("primed TNT shown as " + text(*shown, "Name").value_or("?"));
                    return {};
                }
                if (const auto power = real(e, "explosion_power"); power && *power != 4.0) {
                    unsupported(std::format("primed TNT of explosion power {}", *power));
                    return {};
                }
                out.set_kind(gameplay::EntityKind::primed_tnt);
                // A short in the format, 80 when absent.
                out.tnt().fuse = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "fuse").value_or(80), -32768, 32767));
                if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) out.tnt().lit_by = source_uuid(e, "owner").value_or(entity::Uuid{});
            } else if (falling) {
                const auto carried = content_.block(notation_of(*state));
                if (!carried || carried->is_air()) {
                    unsupported("falling block " + text(*state, "Name").value_or("?"));
                    return {};
                }
                out.set_kind(gameplay::EntityKind::falling_block);
                out.falling().carried = *carried;
                if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
                    out.falling().cancel_drop = integer(e, "CancelDrop").value_or(0) != 0;
                    out.falling().drop_item = integer(e, "DropItem").value_or(1) != 0;
                }
                out.falling().fall_time = static_cast<std::uint32_t>(std::clamp<std::int64_t>(integer(e, "Time").value_or(0), 0, INT32_MAX));
            } else {
                auto stack = content_.stack(*item);
                if (!stack) {
                    unsupported(stack.error());
                    return {};
                }
                out.item().stack = std::move(*stack);
                if (e.find("Owner")) {
                    const auto recipient = source_uuid(e, "Owner");
                    if (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                        !recipient || !out.set_item_owner(contracts::PlayerKey{recipient->high, recipient->low})) {
                        // Even explicit substitution must not turn a private drop into a public one.
                        unsupported("item entity with invalid or inactive Owner");
                        return {};
                    }
                }
                if (e.find("Thrower")) {
                    const auto source = source_uuid(e, "Thrower");
                    if (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                        !source || !out.set_item_thrower(source)) {
                        unsupported("item entity with invalid or inactive Thrower");
                        return {};
                    }
                }
                if (const auto* flag = e.find("NoGravity")) {
                    if (flag->type() != TagType::byte_ || (flag->integer() != 0 && flag->integer() != 1))
                        unsupported("item entity with invalid NoGravity");
                    else if (flag->integer()) {
                        if (!options_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules)
                            unsupported("item NoGravity requires persistent identities and v15");
                        else out.item().no_gravity = true;
                    }
                }
                if (const auto* rotation = e.find("Rotation")) {
                    if (const auto angles = item_rotation(*rotation)) out.item().rotation = *angles;
                    else unsupported("item entity with invalid Rotation");
                }
                // A short in the format; -32768 never ages. The tick count is not
                // saved: it starts again at 0, as when the target versions load it.
                out.item().age = static_cast<std::int32_t>(std::clamp<std::int64_t>(integer(e, "Age").value_or(0), gameplay::item_age_never, 32767));
                out.item().pickup_delay = static_cast<std::uint16_t>(std::clamp<std::int64_t>(integer(e, "PickupDelay").value_or(0), 0, 32767));
                // A nonpositive Health does not indicate removal in an Anvil file.
                // The official servers retain both counters even before the first tick.
                const auto counter = [&](std::string_view key, std::int32_t fallback) {
                    const auto value = integer(e, key);
                    if (e.find(key) && (!value || *value < -32768 || *value > 32767))
                        unsupported(std::format("item entity with invalid {}", key));
                    return static_cast<std::int32_t>(std::clamp<std::int64_t>(value.value_or(fallback), -32768, 32767));
                };
                out.item().health = counter("Health", bundle_.protocol == 769 ? 0 : gameplay::item_health);
                out.item().fire = counter("Fire", 0);
                if (e.find("Invulnerable") && integer(e, "Invulnerable") != 0)
                    unsupported("item entity with Invulnerable");
                if (const auto* value = e.find("PortalCooldown")) {
                    const auto ticks = integer(e, "PortalCooldown");
                    if (options_.entity_namespace && bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
                        if (value->type() != TagType::int_ || !ticks || *ticks < 0 || !imported_.contains(c.pos)) {
                            if (ticks != 0 || value->type() != TagType::int_) unsupported("item entity with PortalCooldown");
                        } else out.item().portal.cooldown = static_cast<std::int32_t>(*ticks);
                    } else if (ticks != 0) unsupported("item entity with PortalCooldown");
                }
            }
            if (e.find("Passengers") && ((!is_boat && id != "minecraft:minecart") || !cart_io)) unsupported("entity passengers");
            // Checked before conversion: inside the border, and no further below or
            // above the world than the rules let entities fall or fly.
            out.position = {(*pos)[0], (*pos)[1], (*pos)[2]};
            if (!contracts::within_border(out.position) || out.position.y < bundle_.shape(dimension_).min_y - 64.0 ||
                out.position.y >= bundle_.shape(dimension_).min_y + bundle_.shape(dimension_).height + 4096.0) {
                unsupported("entity outside the world");
                return {};
            }
            if (motion) out.velocity = {(*motion)[0], (*motion)[1], (*motion)[2]};
            const auto owner = contracts::chunk_of(contracts::block_of(out.position));
            if (owner != c.pos && !imported_.contains(c.pos)) {
                unsupported("entity outside the imported chunks");
                return {};
            }
            const bool waiting = !attachment && !imported_.contains(owner);
            const auto fall_key = bundle_.protocol == 769 ? "FallDistance" : "fall_distance";
            const auto fell = real(e, fall_key);
            if (waiting) {
                const auto* stored = child(c.root, "Position", TagType::int_array);
                const auto delay = integer(e, "PickupDelay");
                out.fall_distance = fell.value_or(0);
                if (!absent || c.pos != owner || !stored || stored->array().size() != 2 ||
                    stored->array()[0] != owner.x || stored->array()[1] != owner.z ||
                    integer(e, "Age") != 0 || !motion || (e.find(fall_key) && !fell) ||
                    (e.find("PickupDelay") && (!delay || *delay < 0 || *delay > 32767)) ||
                    !uuid || *uuid == entity::Uuid{} || !waiting_item(out, imported_, bundle_.shape(dimension_), time_)) {
                    unsupported("entity outside the imported chunks");
                    return {};
                }
            } else {
                const auto speed = [](double v) {
                    return std::isfinite(v) ? std::clamp(v, -gameplay::max_entity_speed, gameplay::max_entity_speed) : 0.0;
                };
                out.velocity = {speed(out.velocity.x), speed(out.velocity.y), speed(out.velocity.z)};
                // How far it has fallen (a double since 1.21.5).
                out.fall_distance = fell && std::isfinite(*fell) ? std::clamp(*fell, 0.0, 65536.0) : 0.0;
            }
            // Legacy saves assign fresh identities, but cannot duplicate an
            // accepted waiting item in the same or another entity record.
            if (!options_.entity_namespace && uuid) {
                const auto [it, inserted] = legacy_uuids_.emplace(*uuid, waiting);
                if (!inserted && (waiting || it->second)) return std::unexpected("duplicate waiting item UUID");
            }
            if ((is_boat || id == "minecraft:minecart") && cart_io && raw.find("Passengers")) {
                const auto* seats = child(raw, "Passengers", TagType::list);
                if (!seats || seats->items().size() > (cargo || !is_boat ? 1U : 2U)) return std::unexpected("invalid boat seats");
                for (const auto& passenger : seats->items()) {
                    const auto identity = source_uuid(passenger);
                    const auto type = text(passenger, "id").value_or("");
                    if (!identity || passenger.find("Passengers") ||
                        (!livestock::kind(type) && !hostile_living::kind(type) && !village::kind(type) &&
                         !undead::kind(type) && !equipped::kind(type) && !(!is_boat && fish::kind(type))))
                        return std::unexpected("unsupported boat passenger");
                    entries.push_back({&passenger, out.uuid});
                }
            }
            out.on_ground = integer(e, "OnGround").value_or(0) != 0;
            out.last_tick = time_;
            entities_.push_back(out);
        }
        return {};
    }

    // False when the two cannot be joined as saved.
    static bool seat(gameplay::Entity& body, const gameplay::Entity& rider) {
        if (body.kind == gameplay::EntityKind::skeleton_horse || body.kind == gameplay::EntityKind::ravager) {
            if (!gameplay::detail::mounts::valid_jockey(body, rider) || body.jockey().value ||
                !gameplay::detail::mounts::adult(body) ||
                rider.position != gameplay::detail::mounts::jockey_seat(body))
                return false;
            body.mob().edit_equipped().jockey = rider.id;
            return true;
        }
        const auto bounds = gameplay::entity_bounds(rider);
        if (!body.is_vehicle() || rider.kind == gameplay::EntityKind::warden ||
            (body.kind == gameplay::EntityKind::boat && bounds.max_x - bounds.min_x >= 1.375) ||
            rider.position.x != body.position.x || rider.position.z != body.position.z) return false;
        const auto& seats = body.vehicle_ride().read().seats;
        const bool two = body.kind == gameplay::EntityKind::boat && !body.boat().chest();
        const std::size_t free = seats[0].occupied();
        if (seats[free].occupied() || (free && !two) || !gameplay::detail::travel::riders(rider).empty() ||
            (!two && body.kind == gameplay::EntityKind::minecart && body.minecart().load.type() != gameplay::CartType::passenger)) return false;
        body.vehicle_ride().edit().seats[free].creature = rider.id;
        return true;
    }

    // Anything else that the save seats on a body rides it without a seat.
    // It keeps the place it was saved at, unless that lies in another column.
    static bool stack(gameplay::Entity& body, gameplay::Entity& rider) {
        if (!gameplay::detail::stacks::carries(body) || body.id == rider.id ||
            body.aboard.read().seats.size() == gameplay::RiderList::most) return false;
        if (contracts::chunk_of(contracts::block_of(body.position)) != contracts::chunk_of(contracts::block_of(rider.position))) {
            rider.position.x = body.position.x;
            rider.position.z = body.position.z;
        }
        body.aboard.edit().seats.push_back({.creature = rider.id});
        return true;
    }

    std::expected<void, std::string> finish_level() {
        auto& s = result_.state;
        auto& l = s.level(dimension_);
        // Containers that lost their data to unsupported content still need a block entity.
        for (const auto& [pos, raw] : l.blocks) {
            const auto s = BlockState::decode(raw).value();
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::jukebox_record(s) == false && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.slots.resize(1);
                box.jukebox_ticks = -1;
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::command_cell::mode(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                contracts::CommandMemory m;
                m.automatic = gameplay::command_cell::mode(s) == contracts::CommandBlockMode::sequence;
                box.program = contracts::CommandRecord(std::move(m));
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::trial_cell::block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.trial = gameplay::trial_cell::empty(gameplay::trial_cell::kind(s));
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::conduit::block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.conduit = gameplay::conduit::Record::idle();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::gateway::block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.gateway.emplace();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::catalyst::block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.catalyst = gameplay::catalyst::Record::idle();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::vibration::shrieker(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.shrieker = gameplay::vibration::ShriekerRecord(gameplay::vibration::Shrieker{});
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::vibration::sensor(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.sensor = gameplay::vibration::SensorRecord(
                    gameplay::vibration::Sensor{.calibrated = gameplay::vibration::calibrated(s)});
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::is_sign(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.sign = gameplay::SignRecord(gameplay::SignText{.hanging = gameplay::hanging_sign(s)});
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::is_campfire(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.slots.resize(4);
                box.campfire.emplace();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::is_decorated_pot(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.slots.resize(1);
                box.pot_sherds = gameplay::brick_sides;
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::heart_block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.heart.edit();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::hive_block(s) && !block_entities_.contains(pos)) {
                auto& box = block_entities_[pos];
                box.kind = BlockType::other;
                box.hive.edit();
                ++created_block_entities_;
            }
            if (bundle_.rules && bundle_.rules->id == contracts::portal_rules &&
                gameplay::brushable(s) && !block_entities_.contains(pos)) {
                block_entities_.emplace(pos, buried({}, 0));
                ++created_block_entities_;
            }
            if (gameplay::has_block_entity(s.type()) && !block_entities_.contains(pos)) {
                block_entities_.emplace(pos, BlockEntity{s.type(), 0, std::vector<contracts::ItemStack>(gameplay::container_size(s.type())), 0});
                ++created_block_entities_;
            }
        }
        l.next_suborder = next_suborder_;
        std::uint64_t order = 0;
        for (auto& [pos, be] : block_entities_) {
            be.order = order++;
            l.block_entities.push_back({pos, std::move(be)});
        }
        l.next_block_entity_order = order;
        if (!l.valid_bound_inventories(false, false))
            return std::unexpected("invalid bound inventory host");
        if (options_.active_spawners() && !l.valid_spawners(false, false))
            return std::unexpected("invalid configured spawner host");
        const auto casters = throwers(entities_);
        std::erase_if(entities_, [&](const auto& e) {
            const auto source = e.throwable_caster();
            if (source == entity::Uuid{} || casters.contains({source, e.kind})) return false;
            const At at(*this, in_level(std::format("at {:.1f} {:.1f} {:.1f}", e.position.x, e.position.y, e.position.z)));
            unsupported("unsupported throwable", 1, "its thrower is not there");
            return true;
        });
        for (auto& e : entities_) {
            e.id = contracts::EntityId{s.next_entity_id++};
            l.entities.push_back(std::move(e));
        }
        if (!passenger_links_.empty()) join_riders(l.entities);
        if (!link_raiders(l)) {
            const At at(*this, dimension_ == contracts::DimensionId::the_end ? "DIM1/data/raids_end.dat" : "data/raids.dat");
            unsupported("raids", 1, "members that do not fit the saved raids");
            result_.state.raids.levels[dimension_ == contracts::DimensionId::the_end] = {};
            for (auto& body : l.entities)
                if (gameplay::raider(body.kind)) {
                    auto& profile = std::get<contracts::RaiderData>(body.mob().edit_equipped().profile.data);
                    profile.raid = profile.wave = 0;
                }
        }
        report().entities += entities_.size();
        if (l.chunks.empty() && !l.sequences.empty()) {
            // Named streams alone retain an otherwise absent level. Its
            // unrelated generators must still start as on first activation.
            l.random = gameplay::initial_level_random(report().seed, dimension_, {}).state();
            l.random_tick = gameplay::initial_random_tick(report().seed, dimension_, {});
        }
        imported_.clear();
        terrain_slots_.clear();
        block_entities_.clear();
        entities_.clear();
        tick_keys_.clear();
        next_suborder_ = 0;
        return {};
    }

    void finish() {
        auto& s = result_.state;
        s.time = time_;
        gameplay::canonicalize(s);
        if (stored_proto_ > 0) note(std::format("{} unfinished columns retained at their original generation stage", stored_proto_));
        if (upgraded_ > 0) note(std::format("{} records of Java Edition 1.21.4 were rewritten for 1.21.8", upgraded_));
        if (proto_chunks_ > 0) note(std::format("{} chunks with incomplete generation were skipped", proto_chunks_));
        if (approximated_ > 0)
            note(std::format("{} moving-piston progress values were rounded to Circuit's model", approximated_));
        note("block entity creation order and the order of entity ids follow chunk position, not the source world's history");

    }

    const contracts::VersionBundle& bundle_;
    ImportOptions options_;
    std::optional<Tag> embedded_;
    Content content_;
    const WorldgenSource* external_;
    gameplay::BiomeField::Handle biomes_;
    ImportResult result_;
    contracts::DimensionId dimension_{contracts::DimensionId::overworld};
    bool have_sequence_settings_{};
    std::uint64_t time_{};
    std::set<ChunkPos> imported_;
    std::map<ChunkPos, std::bitset<1024>> terrain_slots_;
    std::map<entity::Uuid, bool> legacy_uuids_;
    std::set<std::string> substituted_;
    std::map<BlockPos, BlockEntity> block_entities_;
    std::vector<gameplay::Entity> entities_;
    std::vector<std::pair<entity::Uuid, entity::Uuid>> passenger_links_;
    std::map<entity::Uuid, std::pair<std::int32_t, std::int32_t>> raiding_witches_;
    std::map<entity::Uuid, Origin> origins_;
    std::set<entity::Uuid> players_; // known before the first entity is read
    std::optional<std::vector<entity::Uuid>> claimed_; // by the vehicle being read
    std::set<std::tuple<int, BlockPos, BlockType, std::uint32_t>> tick_keys_;
    std::uint64_t next_suborder_{};
    std::size_t counted_chunks_{}, proto_chunks_{}, upgraded_{}, approximated_{}, created_block_entities_{};
    std::size_t stored_proto_{}, pending_room_{gameplay::PendingStructureColumn::max_total};
    std::string place_, name_; // see At
    // A refusal shows the first places only. The list of an import that goes
    // on takes some 60 MB at most.
    static constexpr std::size_t listed_places = 200'000;
    LossList losses_{options_.unsupported == Unsupported::reject ? 0 : listed_places};
    std::vector<ImportLoss>* trial_{}; // where a reading that may be repeated reports
    std::uint64_t renamed_{};
    bool stopped_{};
};

// ---- export -------------------------------------------------------------------

// A compressed data file within the limits of the importer.
std::expected<std::vector<std::byte>, std::string> packed_data(std::span<const std::byte> raw, const std::string& what) {
    if (raw.size() > max_level_bytes) return std::unexpected(what + " exceeds the decoded byte limit");
    auto bytes = gzip(raw);
    if (bytes.size() > max_level_bytes) return std::unexpected(what + " exceeds the compressed byte limit");
    return bytes;
}
std::expected<void, std::string> write_data(const fs::path& file, const Tag& root) {
    const auto name = file.filename().string();
    const auto raw = bounded_nbt(root, max_level_bytes, name);
    if (!raw) return std::unexpected(raw.error());
    const auto bytes = packed_data(*raw, name);
    if (!bytes) return std::unexpected(bytes.error());
    return write_file(file, *bytes);
}

class Exporter {
public:
    Exporter(const WorldDump& state, const contracts::VersionBundle& bundle, const ExportOptions& options,
             std::optional<ExperimentIdentity> experiment, const WorldgenSource* external,
             contracts::DimensionId dimension = contracts::DimensionId::overworld)
        : world_(state), state_(state.level(dimension)), bundle_(bundle), options_(options),
          content_(bundle, options.components), external_(external) {
        report_.experiment = std::move(experiment);
        for (const auto& [p, raw] : state_.blocks) {
            const auto state = BlockState::decode(raw);
            if (!state) throw std::invalid_argument("invalid block state in exported column");
            blocks_.emplace(p, *state);
        }
    }

    // A vehicle with its passengers, or one entity alone, in the saved form.
    std::expected<Tag, std::string> actor(const std::vector<const gameplay::Entity*>& group) {
        const auto region = entity_chunk_tag(contracts::chunk_of(contracts::block_of(group.front()->position)), group);
        const auto* list = child(region, "Entities", TagType::list);
        if (!refused_.empty()) return std::unexpected("unsupported " + refused_.begin()->first);
        if (!list || list->items().size() != 1) return std::unexpected("unsupported entity");
        return list->items().front();
    }

    // The contents of one block without its position.
    std::expected<Tag, std::string> contents(BlockState state, const BlockEntity& be) {
        blocks_.insert_or_assign(BlockPos{}, state);
        const auto full = block_entity_tag({}, be);
        if (!refused_.empty()) return std::unexpected("unsupported " + refused_.begin()->first);
        auto out = Tag::compound();
        for (std::size_t i = 0; i < full.keys().size(); ++i)
            if (const auto& key = full.keys()[i]; key != "x" && key != "y" && key != "z" && key != "keepPacked") out.set(key, full.items()[i]);
        return out;
    }

    std::expected<ExportReport, std::string> run(const fs::path& requested) {
        const auto target = export_destination(requested);
        if (world_.default_game_mode && (*world_.default_game_mode > 3 || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("Anvil default game mode requires v15 and a value from 0 to 3");
        if (!world_.bossbars.empty() && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
            !gameplay::BossBars{}.restore(world_.bossbars.image())))
            return std::unexpected("invalid or inactive global boss bars");
        if (world_.bossbars.image().order)
            report_.notes.push_back("Anvil rebuilds boss bar iteration order from persistent keys");
        if (!world_.scores.empty() && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
            !gameplay::Scoreboard::restore(world_.scores.image())))
            return std::unexpected("invalid or inactive global scoreboard");
        for (const auto& objective : world_.scores.image().objectives)
            if (!valid_criterion(objective.settings.criterion, bundle_.protocol))
                return std::unexpected(std::format("unsupported scoreboard criterion {} for objective {}",
                                                   objective.settings.criterion, objective.name));
        if (!world_.scores.image().holders.empty())
            report_.notes.push_back("Anvil rebuilds the scoreboard holder index from saved scores");
        if (world_.end_fight && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
            !world_.end_fight->valid())) return std::unexpected("Anvil cannot preserve this DragonFight");
        if (!world_.command_storage.empty() && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
            !gameplay::CommandStore{}.restore(world_.command_storage.image())))
            return std::unexpected("invalid or inactive command storage");
        if (options_.players) {
            if (!world_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules)
                return std::unexpected("player data requires v15 and a persistent world namespace");
            if (!options_.write_dimensions && std::ranges::any_of(world_.players, [](const auto& p) {
                    return p.avatar && p.avatar->dimension != contracts::DimensionId::overworld;
                })) return std::unexpected("player outside the overworld requires dimension export");
            if (!gameplay::detail::boats::valid_links(world_)) return std::unexpected("broken live boat seat");
            report_.players = world_.players.size();
        } else if (!world_.players.empty()) {
            report_.notes.emplace_back("player data is not exported");
        }
        if (auto ok = check_dimensions(); !ok) return std::unexpected(ok.error());
        if (auto ok = check_maps(); !ok) return std::unexpected(ok.error());
        if (auto ok = validate_level(); !ok) return std::unexpected(ok.error());
        if (world_.border != contracts::WorldBorder{} && (!world_.border.valid() || !bundle_.rules ||
                                                          bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("invalid world border");
        if (world_.world_spawn && (!world_.world_spawn->valid() || !bundle_.rules ||
                                   bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("invalid shared world spawn");
        // SpawnY counts from the player's feet, one block above the ground.
        if (!std::isfinite(options_.spawn_angle) || (options_.void_preset && options_.spawn_angle != 0.f))
            return std::unexpected("invalid SpawnAngle");
        if (options_.spawn.y == INT32_MAX) return std::unexpected("SpawnY exceeds the signed Int range");
        if (options_.void_preset) {
            if (options_.flat_biome != empty_biome || !known_biome(bundle_, options_.flat_biome) || !options_.flat_layers.empty() ||
                !valid_void_spawn(options_.spawn, bundle_.world, *options_.void_preset) ||
                (options_.floor_y != ExportOptions{}.floor_y && options_.floor_y != options_.spawn.y))
                return std::unexpected("incompatible void preset, biome, floor or spawn");
        } else {
            if (options_.flat_biome != plains &&
                ((options_.flat_layers.empty() && !(external_ && external_->flat_structures())) ||
                 !known_biome(bundle_, options_.flat_biome)))
                return std::unexpected("a fixed non-plains biome requires explicit flat layers and a known biome ID");
            if (options_.flat_layers.empty()) {
                if (!bundle_.world.contains_y(options_.floor_y)) return std::unexpected("floor height outside the overworld");
            } else {
                const auto valid = gameplay::expand_flat_layers(bundle_, options_.flat_layers);
                if (!valid) return std::unexpected(valid.error());
            }
        }
        std::error_code ec;
        if (fs::exists(target, ec)) return std::unexpected(std::format("{} already exists", target.string()));
        const auto partial = fs::path(target.string() + ".partial");
        if (partial.has_parent_path()) {
            fs::create_directories(partial.parent_path(), ec);
            if (ec) return std::unexpected(std::format("cannot create {}", partial.parent_path().string()));
        }
        if (!fs::create_directory(partial, ec))
            return std::unexpected(std::format("cannot reserve {}", partial.string()));
        if (!fs::create_directory(partial / "region", ec) || !fs::create_directory(partial / "entities", ec) ||
            !fs::create_directory(partial / "data", ec)) {
            fs::remove_all(partial, ec);
            return std::unexpected(std::format("cannot create {}", partial.string()));
        }
        std::expected<void, std::string> ok;
        try {
            ok = write_all(partial);
            if (ok && options_.write_dimensions) ok = write_extra_levels(partial);
        } catch (const std::exception& e) {
            // Something in the world has no saved form. Leave no directory
            // behind that would stop the next export.
            ok = std::unexpected(std::string(e.what()));
        }
        if (ok) {
            fs::rename(partial, target, ec);
            if (ec) ok = std::unexpected(std::format("cannot rename {} to {}: {}", partial.string(), target.string(), ec.message()));
        }
        if (!ok) {
            fs::remove_all(partial, ec);
            return std::unexpected(ok.error());
        }
        return report_;
    }

private:
    BlockState at(BlockPos p) const {
        const auto it = blocks_.find(p);
        return it == blocks_.end() ? gameplay::blocks::air() : it->second;
    }

    std::expected<void, std::string> check_maps() const {
        if (world_.last_map_id < -1) return std::unexpected("invalid last map id");
        // Gaps are legal. Two maps with the same id would overwrite one file.
        std::set<std::int32_t> ids;
        for (const auto& map : world_.maps) {
            if (map.id < 0 || map.id > world_.last_map_id || !ids.insert(map.id).second)
                return std::unexpected(std::format("invalid or duplicate map id {}", map.id));
            if (map.scale > gameplay::max_map_scale || map.colors.size() != gameplay::map_pixels ||
                !contracts::valid_dimension(static_cast<std::uint8_t>(map.dimension)) || !map.valid_markers())
                return std::unexpected(std::format("invalid map data for map {}", map.id));
        }
        return {};
    }

    std::expected<void, std::string> check_dimensions() const {
        if (!options_.write_dimensions) {
            if (!options_.other_forced.empty()) return std::unexpected("dimension tickets require dimension export");
            if (!world_.raids.levels[1].empty()) return std::unexpected("End raids require dimension export");
            for (const auto& level : world_.levels)
                if (level.dimension != contracts::DimensionId::overworld)
                    return std::unexpected(std::format("the world has state in {}; Anvil export writes the overworld only yet",
                                                       contracts::dimension_name(level.dimension)));
            if (world_.levels.size() > 1) return std::unexpected("duplicate overworld");
            if (state_.chunks.size() + state_.pending_structures.size() > ImportOptions{}.max_chunks)
                return std::unexpected("too many chunks for default import");
            return {};
        }
        if (!world_.entity_namespace || !bundle_.rules || bundle_.rules->id != contracts::portal_rules)
            return std::unexpected("dimension export requires v15 and a world namespace");
        std::optional<contracts::ChunkKey> previous;
        for (const auto& key : options_.other_forced) {
            if ((key.dimension != contracts::DimensionId::the_nether && key.dimension != contracts::DimensionId::the_end) ||
                (previous && *previous >= key))
                return std::unexpected("invalid or unordered forced chunks outside the overworld");
            previous = key;
        }
        std::set<contracts::DimensionId> seen;
        std::set<contracts::EntityId> ids;
        std::size_t count{};
        for (const auto& level : world_.levels) {
            if (std::ranges::find(contracts::level_order, level.dimension) == contracts::level_order.end() ||
                !seen.insert(level.dimension).second)
                return std::unexpected("invalid or duplicate dimension");
            std::set<ChunkPos> owners;
            for (const auto& c : level.chunks) owners.insert(c.pos);
            for (const auto& [pos, entry] : level.pending_structures) owners.insert(pos);
            for (const auto& e : level.entities) {
                if (!e.id.value || e.id.value >= world_.next_entity_id || !ids.insert(e.id).second)
                    return std::unexpected("invalid or duplicate entity id across dimensions");
                owners.insert(contracts::chunk_of(contracts::block_of({e.position.x, 0, e.position.z})));
            }
            if (owners.size() > ImportOptions{}.max_chunks - count)
                return std::unexpected("too many chunks for default import across dimensions");
            count += owners.size();
        }
        return {};
    }

    // The dimension folders share one staging directory with level.dat.
    // Each uses its own chunk coordinates, palette, forced tickets and
    // sequence table. Only the overworld writer emits global saved data.
    std::expected<void, std::string> write_extra_levels(const fs::path& root) {
        for (const auto dim : {contracts::DimensionId::the_nether, contracts::DimensionId::the_end}) {
            const bool nether = dim == contracts::DimensionId::the_nether;
            auto opts = options_;
            opts.forced_chunks.clear();
            for (auto key : options_.other_forced)
                if (key.dimension == dim) opts.forced_chunks.push_back(key.pos);
            // A level can hold nothing yet but the clock of its raids.
            const bool raids = !nether && !world_.raids.levels[1].empty();
            if (opts.forced_chunks.empty() && !raids && std::ranges::none_of(world_.levels, [&](const auto& l) {
                    return l.dimension == dim;
                })) continue;
            const auto dir = root / (nether ? "DIM-1" : "DIM1");
            opts.flat_biome = nether ? "minecraft:nether_wastes" : "minecraft:the_end";
            Exporter child(world_, bundle_, opts, {}, nullptr, dim);
            child.biomes_ = gameplay::BiomeField::select(biomes_, dim);
            if (auto ok = child.validate_level(); !ok) return ok;
            std::error_code ec;
            if (!fs::create_directory(dir, ec) || !fs::create_directory(dir / "region", ec) ||
                !fs::create_directory(dir / "entities", ec) || !fs::create_directory(dir / "data", ec))
                return std::unexpected(std::format("cannot create {}", dir.string()));
            if (auto ok = child.write_all(dir); !ok)
                return std::unexpected(std::format("{}: {}", contracts::dimension_name(dim), ok.error()));
            const auto& report = child.report_;
            report_.chunks += report.chunks;
            report_.regions += report.regions;
            report_.entities += report.entities;
            report_.block_entities += report.block_entities;
            report_.scheduled_ticks += report.scheduled_ticks;
            for (const auto& note : report.notes)
                report_.notes.push_back(std::format("{}: {}", contracts::dimension_name(dim), note));
        }
        return {};
    }

    // Why the format or its codecs cannot hold an entity.
    std::expected<void, std::string> check_entity(const gameplay::Entity& entity, const std::set<CastKey>& casters) const {
        if (!entity.supports_locator(bundle_)) return std::unexpected("unsupported entity locator");
        if (entity.leash() && (!world_.entity_namespace || !bundle_.rules ||
                               bundle_.rules->id != contracts::portal_rules ||
                               !entity.leash_body() || !entity.leash()->valid() ||
                               entity.uuid == entity.leash()->holder ||
                               (entity.leash()->home && (bundle_.protocol != 772 || entity.kind == gameplay::EntityKind::boat))))
            return std::unexpected("invalid or unsupported leash");
        // A contact with a portal has no Anvil field. It can wait for good
        // in a column without entity ticks, so the export forgets it.
        if (entity.gateway_cell && (!entity.valid_transit() || !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("invalid or unsupported portal contact");
        if (entity.gateway_wait && (!entity.valid_transit() || !world_.entity_namespace ||
                                     !bundle_.rules || bundle_.rules->id != contracts::portal_rules))
            return std::unexpected("invalid or unsupported gateway cooldown");
        if (entity.directional_projectile() || entity.kind == gameplay::EntityKind::area_effect_cloud ||
            entity.kind == gameplay::EntityKind::eye_of_ender || entity.kind == gameplay::EntityKind::ominous_item_spawner || entity.kind == gameplay::EntityKind::evoker_fangs ||
            entity.hanging() || entity.exhibition()) {
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !projectiles::supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve this fireball, cloud, evoker fangs, wall object, display, marker, interaction or ominous item spawner");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::trident) {
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !projectiles::supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve this thrown trident");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::ender_dragon) {
            const auto& dragon = entity.dragon();
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !end_actor_supported(entity, bundle_, state_.dimension) ||
                (bundle_.protocol == 769 && (dragon.last_mob != circuit::entity::Uuid{} ||
                                            dragon.last_player != circuit::entity::Uuid{})) ||
                (bundle_.protocol == 772 && dragon.zero_drops))
                return std::unexpected("Anvil cannot preserve this Ender dragon");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::end_crystal) {
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !end_actor_supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve this End crystal");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::firework_rocket) {
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !projectiles::supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve this firework rocket");
            return {};
        }
        if (gameplay::equipped_kind(entity.kind)) {
            auto fields = Tag::compound();
            if (!world_.entity_namespace || !equipped::write(fields, unseated(entity), bundle_, state_.dimension,
                                                             living_stacks(content_)) ||
                (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name())))
                return std::unexpected("Anvil cannot preserve equipped actor");
            return {};
        }
        if (entity.village_family()) {
            auto fields = Tag::compound();
            if (!world_.entity_namespace || !village::write(fields, entity, bundle_, state_.dimension,
                                                             living_stacks(content_)) ||
                (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name())))
                return std::unexpected("Anvil cannot preserve village resident or offers");
            return {};
        }
        if (entity.undead_family()) {
            auto fields = Tag::compound();
            if (!world_.entity_namespace || !undead::write(fields, entity, bundle_, state_.dimension,
                                                           living_stacks(content_)) ||
                (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name())))
                return std::unexpected("Anvil cannot preserve undead creature");
            return {};
        }
        if (hostile_living::supported_kind(entity)) {
            if (!world_.entity_namespace) return std::unexpected("Anvil monsters need a persistent entity namespace");
            if (const auto problem = hostile_living::fault(entity, bundle_, state_.dimension))
                return std::unexpected(std::format("Anvil cannot preserve {} ({})",
                                                   gameplay::entity_kind_name(entity.kind), *problem));
            if (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name()))
                return std::unexpected("Anvil cannot preserve this monster name");
            return {};
        }
        if (entity.fish_family()) {
            if (!world_.entity_namespace) return std::unexpected("Anvil fish need a persistent entity namespace");
            if (const auto problem = fish::fault(entity, bundle_, state_.dimension))
                return std::unexpected(std::format("Anvil cannot preserve fish ({})", *problem));
            if (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name()))
                return std::unexpected("Anvil cannot preserve this fish name");
            return {};
        }
        if ((gameplay::animal_species(entity.kind) || entity.kind == gameplay::EntityKind::endermite) &&
            bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            if (!world_.entity_namespace || !livestock::supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve this animal");
            if (!entity.supports_animal_name(bundle_) ||
                (!entity.animal_name().empty() && !saved_animal_name(content_, entity.animal_name())))
                return std::unexpected("Anvil cannot preserve this animal name");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::endermite)
            return std::unexpected("Anvil cannot preserve an endermite");
        if (projectiles::extended_throw(entity)) {
            if (entity.matches_kind()) {
                const auto source = entity.throwable_caster();
                if (source != entity::Uuid{} && !casters.contains({source, entity.kind}))
                    return std::unexpected(entity.kind == gameplay::EntityKind::snowball ?
                        "Anvil cannot identify the caster of a snowball" :
                        "Anvil cannot identify the caster of a splash potion");
            }
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !projectiles::supported(entity, bundle_, state_.dimension)) {
                if (entity.kind == gameplay::EntityKind::snowball)
                    return std::unexpected("Anvil cannot preserve player snowball state");
                return std::unexpected("Anvil cannot preserve this throwable");
            }
            return {};
        }
        if (entity.kind == gameplay::EntityKind::arrow && entity.matches_kind() && entity.arrow().shot) {
            if (!world_.entity_namespace || entity.last_tick > world_.time ||
                !projectiles::supported(entity, bundle_, state_.dimension))
                return std::unexpected("Anvil cannot preserve player arrow state");
            return {};
        }
        // Plain tags of items, vehicles and the like are written with the entity.
        if (gameplay::has_separate_tag_slot(entity.kind) && !entity.projectile_tags().values().empty())
            return std::unexpected("Anvil cannot preserve tags on a legacy projectile");
        if (entity.kind == gameplay::EntityKind::boat && (entity.boat().extended() || entity.vehicle_ride().read().active())) {
            if (!world_.entity_namespace || !entity.supports_cart(bundle_) || !entity.has_active_kind(contracts::portal_rules) ||
                (entity.boat().load && !entity.boat().load->name.empty() && !saved_animal_name(content_, entity.boat().load->name)))
                return std::unexpected("Anvil cannot preserve this boat load");
            return {};
        }
        if (entity.kind == gameplay::EntityKind::minecart &&
            (entity.minecart().load || entity.minecart().ride.read().active())) {
            if (!world_.entity_namespace || !entity.supports_cart(bundle_) ||
                !entity.has_active_kind(contracts::portal_rules) ||
                (entity.minecart().load && !entity.minecart().load->name.empty() && !saved_animal_name(content_, entity.minecart().load->name)))
                return std::unexpected("Anvil cannot preserve this minecart load");
            return {};
        }
        // Among the remaining kinds only items have versioned extensions,
        // apart from the portal state that every kind can have.
        const auto rules = (entity.kind == gameplay::EntityKind::item || entity.in_transit()) && bundle_.rules
            ? bundle_.rules->id : std::string_view{};
        if (!entity.has_active_kind(rules)) return std::unexpected("cannot export an invalid or inactive entity kind");
        // Only the signed nonnegative cooldown has a native Anvil
        // field. A pending crossing is forgotten like other contacts.
        if (entity.has_item_portal_state() &&
            (rules != contracts::portal_rules || !world_.entity_namespace || !entity.item().portal.accepts(state_.dimension) ||
             gameplay::entity_payload_fault(entity)))
            return std::unexpected("Anvil cannot preserve item portal state");
        if (entity.item_owner() && (!world_.entity_namespace || rules != contracts::portal_rules ||
                                    gameplay::entity_payload_fault(entity)))
            return std::unexpected("Anvil cannot preserve item Owner");
        if (entity.item_thrower() && (!world_.entity_namespace || rules != contracts::portal_rules ||
                                      gameplay::entity_payload_fault(entity)))
            return std::unexpected("Anvil cannot preserve item Thrower");
        if (entity.command_summoned_item()) return std::unexpected("Anvil cannot preserve a command item origin");
        if (entity.gravity_free_item() && (!world_.entity_namespace || !entity.supports_item_origin(bundle_) ||
                                           !gameplay::valid_velocity(entity.velocity) || gameplay::entity_payload_fault(entity)))
            return std::unexpected("cannot export an invalid item gravity state");
        if (!contracts::within_border(entity.position)) return std::unexpected("cannot export an entity outside the world");
        if (entity.kind == gameplay::EntityKind::item && (!entity.matches_kind() || !entity.item().rotation.finite()))
            return std::unexpected("invalid item rotation");
        return {};
    }

    std::expected<void, std::string> validate_level() const {
        if (world_.has_saved_pearls()) return std::unexpected("Anvil cannot preserve offline player pearls");
        const auto& selection = options_.structures;
        if (selection.customized()) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !world_.entity_namespace ||
                !selection.valid())
                return std::unexpected("structure settings require v15, valid set IDs and a world namespace");
            if ((external_ && !external_->tree() && !external_->flat_structures() &&
                 (selection.inherit_flat || !selection.flat_sets.empty())) ||
                (options_.void_preset && (selection.inherit_flat ||
                    (!selection.flat_sets.empty() && !options_.void_preset->explicit_structure_overrides))))
                return std::unexpected("structure set list disagrees with the selected generator");
        }
        if (options_.bonus_chest && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !world_.entity_namespace))
            return std::unexpected("a generated bonus chest requires v15 and a world namespace");
        if (!world_.traders.valid()) return std::unexpected("invalid wandering trader clock");
        if (!state_.valid_spawners(false, false)) return std::unexpected("invalid configured spawner or host");
        if (std::ranges::any_of(state_.block_entities, [](const auto& entry) {
                return entry.second.loot || entry.second.loot.seed;
            }) && !state_.valid_bound_inventories(false, false))
            return std::unexpected("invalid loot chest or host");
        for (const auto& [pos, be] : state_.block_entities) {
            if (be.loot && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                            !world_.entity_namespace ||
                            !bundle_.shape(state_.dimension).contains_y(pos.y)))
                return std::unexpected("unsupported deferred loot chest state or release");
            if (!be.spawner) continue;
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !world_.entity_namespace ||
                !bundle_.shape(state_.dimension).contains_y(pos.y))
                return std::unexpected("configured spawner export requires v15 and a world namespace");
        }
        const bool structures = bundle_.rules && bundle_.rules->id == contracts::portal_rules;
        auto room = gameplay::PendingStructureColumn::max_total;
        if (state_.pending_structures.size() > gameplay::PendingStructureColumn::max_columns)
            return std::unexpected("too many unfinished structure columns");
        for (const auto& [pos, entry] : state_.pending_structures) {
            if (!structures || !entry.accepts(bundle_.protocol, state_.dimension, pos) || entry.bytes().size() > room)
                return std::unexpected("unsupported unfinished structure column");
            room -= entry.bytes().size();
        }
        for (const auto& chunk : state_.chunks) {
            if (state_.pending_structures.contains(chunk.pos) || (chunk.structures &&
                (!structures || !chunk.structures.accepts(bundle_.protocol, state_.dimension, chunk.pos))))
                return std::unexpected("inconsistent structure index or release");
            if (!inside_world(chunk.pos)) return std::unexpected("cannot export a chunk outside the world");
            if (chunk.inhabited_time < 0 || (chunk.inhabited_time && (!bundle_.rules || bundle_.rules->id != contracts::portal_rules)))
                return std::unexpected("invalid or inactive InhabitedTime");
        }
        const auto casters = throwers(state_.entities);
        for (const auto& entity : state_.entities) {
            if (auto ok = check_entity(entity, casters); !ok)
                return std::unexpected(std::format("{} ({} at {:.1f} {:.1f} {:.1f}{})", ok.error(), gameplay::entity_kind_name(entity.kind),
                    entity.position.x, entity.position.y, entity.position.z,
                    state_.dimension == contracts::DimensionId::overworld ? "" :
                    std::format(" in {}", contracts::dimension_name(state_.dimension))));
        }
        for (const auto& [pos, be] : state_.block_entities)
            if (!be.valid_cooldown(bundle_.rules && contracts::has_player_rules(bundle_.rules->id)) ||
                (be.cooldown < 0 && !at(pos).is(BlockType::hopper)))
                return std::unexpected("invalid block entity cooldown");
        for (const auto& [pos, be] : state_.block_entities) {
            if (be.kind != BlockType::furnace) continue;
            for (const auto& [name, value] : {std::pair{"cooking_time_spent", be.cook_time}, std::pair{"cooking_total_time", be.cook_total},
                                              std::pair{"lit_time_remaining", be.lit_time}, std::pair{"lit_total_time", be.lit_total}})
                if (!std::in_range<std::int16_t>(value))
                    return std::unexpected(std::format("the furnace at {} {} {}{} has {} {}; the Anvil format holds at most 32767",
                        pos.x, pos.y, pos.z, state_.dimension == contracts::DimensionId::overworld ? "" :
                        std::format(" in {}", contracts::dimension_name(state_.dimension)), name, value));
        }
        for (const auto& [list, tick] : state_.ticks) {
            if (tick.registry_target) {
                if (!world_.entity_namespace || !gameplay::valid_tick_target(bundle_, list, tick) ||
                    !contracts::within_border(tick.pos) || !bundle_.shape(state_.dimension).contains_y(tick.pos.y))
                    return std::unexpected("invalid precise scheduled target");
            } else if (list == contracts::TickList::block && tick.block == BlockType::other &&
                       bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
                return std::unexpected("cannot recover the original registry name of a historical scheduled tick");
            }
        }
        if (!state_.block_events.empty())
            return std::unexpected("the state has pending block events, which the Anvil format cannot hold; export between ticks");
        if (options_.forced_chunks.size() > ImportOptions{}.max_chunks)
            return std::unexpected("data/chunks.dat: too many forced chunks for default import");
        if (auto valid = check_forced_chunks(options_.forced_chunks, bundle_.limits); !valid)
            return std::unexpected("data/chunks.dat: " + valid.error());
        for (const auto& chunk : state_.chunks) {
            if (!chunk.biomes) continue;
            if (!options_.write_dimensions || !chunk.biomes.accepts(state_.dimension))
                return std::unexpected("stored biome palette requires a matching dimension");
            for (const auto& id : chunk.biomes.palette())
                if (!known_biome(bundle_, id)) return std::unexpected("unknown stored biome " + id);
        }
        return {};
    }

    std::expected<void, std::string> write_all(const fs::path& dir) {
        if (external_) {
            auto source = external_->biomes(bundle_, options_.seed);
            if (!source) return std::unexpected(source.error());
            biomes_ = std::move(*source);
            if (auto ok = external_->write_pack(dir); !ok) return ok;
            if (auto ok = external_->check_pack(bundle_, dir); !ok) return ok;
            report_.notes.push_back(external_->vanilla() ? "referenced built-in generator " + external_->label() :
                                                           "included custom generator with " + external_->entry());
        }
        std::map<std::pair<std::int32_t, std::int32_t>, std::vector<std::pair<ChunkPos, Tag>>> regions, entity_regions;
        std::map<ChunkPos, std::vector<const std::pair<BlockPos, BlockEntity>*>> block_entities;
        for (const auto& be : state_.block_entities) block_entities[contracts::chunk_of(be.first)].push_back(&be);
        std::map<ChunkPos, std::vector<const WorldDump::PendingTick*>> ticks;
        std::map<ChunkPos, std::vector<const gameplay::Entity*>> entities;
        std::set<ChunkPos> terrain;
        for (const auto& c : state_.chunks)
            if (!terrain.insert(c.pos).second) return std::unexpected("duplicate terrain column");
        for (const auto& [pos, be] : state_.block_entities)
            if (!terrain.contains(contracts::chunk_of(pos)))
                return std::unexpected(be.spawner ? "spawner without its column" : "block entity without its column");
        for (const auto& entry : state_.ticks) {
            const auto owner = contracts::chunk_of(entry.tick.pos);
            if (!terrain.contains(owner))
                return std::unexpected("scheduled target without its column");
            ticks[owner].push_back(&entry);
        }
        std::set<contracts::EntityId> ids;
        std::size_t cold_fish{}, cold_ground{}, cold_endermen{}, cold_breezes{}, cold_fliers{}, cold_residents{}, cold_village{}, cold_undead{}, cold_equipped{}, cold_carts{}, cold_boats{}, cold_drives{}, cold_clouds{}, cold_balls{}, cold_ominous{}, cold_fangs{}, cold_wall{}, cold_eyes{}, cold_display{}, unbound_vexes{}, lost_contacts{};
        auto counted = terrain.size() + state_.pending_structures.size();
        if (counted > ImportOptions{}.max_chunks)
            return std::unexpected("too many terrain and structure columns for default import");
        std::set<contracts::EntityId> attached;
        if (options_.players) {
            for (const auto& player : world_.players) {
                if (!player.avatar || !player.avatar->vehicle.value || player.avatar->dimension != state_.dimension) continue;
                const auto it = std::ranges::lower_bound(state_.entities, player.avatar->vehicle, {}, &gameplay::Entity::id);
                if (it == state_.entities.end() || it->id != player.avatar->vehicle) continue;
                const auto group = gameplay::detail::stacks::whole(*it, state_.entities);
                if (gameplay::detail::stacks::leaving(group).carrier)
                    for (const auto* body : group) attached.insert(body->id);
            }
        }
        // A rider is written with what it rides, whose column it may lie outside of.
        std::map<contracts::EntityId, const gameplay::Entity*> carriers;
        for (const auto& e : state_.entities)
            for (const auto rider : gameplay::detail::travel::riders(e)) carriers.emplace(rider, &e);
        std::map<contracts::EntityId, ChunkPos> aboard;
        for (const auto& [rider, carrier] : carriers) {
            const auto* lead = carrier;
            for (auto it = carriers.find(lead->id); it != carriers.end(); it = carriers.find(lead->id)) lead = it->second;
            aboard.emplace(rider, contracts::chunk_of(contracts::block_of({lead->position.x, 0, lead->position.z})));
        }
        for (const auto& e : state_.entities) {
            if (e.gateway_cell || (e.kind == gameplay::EntityKind::item && e.item().portal.waiting())) ++lost_contacts;
            if (attached.contains(e.id)) continue;
            if (e.fireball_family() && e.fireball().in_water) ++cold_balls;
            if (e.kind == gameplay::EntityKind::ominous_item_spawner && e.tick_count) ++cold_ominous;
            if (e.kind == gameplay::EntityKind::evoker_fangs && e.fangs().active) ++cold_fangs;
            if (e.exhibition() && e.exhibit().object.transform.start) ++cold_display;
            if (e.kind == gameplay::EntityKind::eye_of_ender && (e.tick_count || e.eye().guided)) ++cold_eyes;
            if (e.hanging() && (e.wall().support_ticks || (bundle_.protocol == 769 &&
                e.wall().object.item.empty() && (e.wall().object.rotation || e.wall().object.chance != 1.f)))) ++cold_wall;
            if (e.kind == gameplay::EntityKind::area_effect_cloud && !e.area_cloud().victims.empty()) ++cold_clouds;
            if (hostile_living::ground(e.kind) && hostile_living::cold(e)) ++cold_ground;
            if (e.kind == gameplay::EntityKind::enderman && hostile_living::cold(e)) ++cold_endermen;
            if (e.kind == gameplay::EntityKind::breeze && hostile_living::cold(e)) ++cold_breezes;
            if (e.fire_mob() && hostile_living::cold(e)) ++cold_fliers;
            if (hostile_living::resident(e.kind) && hostile_living::cold(e)) ++cold_residents;
            if (e.village_family() && village::cold(e)) ++cold_village;
            if (e.undead_family() && !e.village_family() && undead::cold(e)) ++cold_undead;
            if (gameplay::equipped_kind(e.kind) && equipped::cold(e)) ++cold_equipped;
            if (bundle_.protocol == 769 && e.kind == gameplay::EntityKind::vex &&
                std::get<contracts::VexData>(e.mob().equipped().profile.data).owner != contracts::PlayerKey{})
                ++unbound_vexes;
            if (e.kind == gameplay::EntityKind::boat) {
                const auto& b = e.boat();
                const auto& ride = b.ride.read();
                if (ride.paddles || ride.submerged || (b.load && (b.load->damage || b.load->hurt || b.load->reversed)))
                    ++cold_boats;
            }
            if (e.kind == gameplay::EntityKind::minecart && e.minecart().load &&
                (e.minecart().load->damage || e.minecart().load->hurt || e.minecart().load->reversed)) ++cold_carts;
            if (e.kind == gameplay::EntityKind::minecart && e.minecart().load.type() == gameplay::CartType::furnace) {
                const auto& drive = std::get<contracts::FurnaceCart>(e.minecart().load->device);
                if (drive.burning || drive.push_y != 0. || std::signbit(drive.push_y)) ++cold_drives;
            }
            if (e.fish_family() && (e.fish().activity.present() || e.fish().idle_ticks)) ++cold_fish;
            const auto ride = aboard.find(e.id);
            const auto owner = ride != aboard.end() ? ride->second : contracts::chunk_of(contracts::block_of({e.position.x, 0, e.position.z}));
            const auto [it, first] = entities.try_emplace(owner);
            if (!ids.insert(e.id).second) return std::unexpected("duplicate entity id");
            if (!terrain.contains(owner)) {
                if (state_.pending_structures.contains(owner)) return std::unexpected("entity in unfinished terrain");
                if (!e.id.value || e.id.value >= world_.next_entity_id || !waiting_item(e, terrain, bundle_.shape(state_.dimension), world_.time))
                    return std::unexpected(std::format("entity outside the exported chunks at [{}, {}]", owner.x, owner.z));
                if (first && ++counted > ImportOptions{}.max_chunks)
                    return std::unexpected("too many chunks for default import with waiting items");
            }
            it->second.push_back(&e);
        }
        std::map<ChunkPos, std::vector<const std::pair<BlockPos, std::uint32_t>*>> blocks;
        if (blocks_.size() != state_.blocks.size()) return std::unexpected("duplicate exported block position");
        for (const auto& c : state_.chunks) blocks.try_emplace(c.pos);
        for (const auto& b : state_.blocks) {
            const auto owner = blocks.find(contracts::chunk_of(b.first));
            if (owner == blocks.end()) return std::unexpected("block outside the exported chunks");
            if (!bundle_.shape(state_.dimension).contains_y(b.first.y))
                return std::unexpected(state_.dimension == contracts::DimensionId::overworld
                    ? "block outside the overworld height" : "block outside the dimension height");
            owner->second.push_back(&b);
        }
        for (const auto& c : state_.chunks) {
            const auto region = std::pair{c.pos.x >> 5, c.pos.z >> 5};
            regions[region].emplace_back(c.pos, chunk_tag(c, blocks[c.pos], block_entities[c.pos], ticks[c.pos]));
            ++report_.chunks;
        }
        for (const auto& [pos, entry] : state_.pending_structures)
            regions[{pos.x >> 5, pos.z >> 5}].emplace_back(pos, saved_structures(entry.bytes()));
        if (!state_.pending_structures.empty())
            report_.notes.push_back(std::format("{} unfinished columns written at original generation stage",
                                                state_.pending_structures.size()));
        for (const auto& [pos, entries] : entities)
            entity_regions[{pos.x >> 5, pos.z >> 5}].emplace_back(pos, entity_chunk_tag(pos, entries));
        // Those that leave with a player are written into the file of that player.
        if (report_.entities + attached.size() != state_.entities.size()) return std::unexpected("incomplete entity export");
        // Content the Anvil format of Circuit cannot write yet fails the export.
        if (!refused_.empty()) {
            std::string list;
            for (const auto& [kind, count] : refused_) list += std::format("\n  {} ({})", kind, count);
            return std::unexpected("the world holds content Circuit cannot write to Anvil yet; nothing was exported:" + list);
        }
        for (const auto& [rc, chunks] : regions)
            if (auto ok = write_region(dir / "region" / std::format("r.{}.{}.mca", rc.first, rc.second), chunks,
                                      options_.max_chunk_bytes, options_.max_region_bytes); !ok) return ok;
        for (const auto& [rc, chunks] : entity_regions)
            if (auto ok = write_region(dir / "entities" / std::format("r.{}.{}.mca", rc.first, rc.second), chunks,
                                      options_.max_chunk_bytes, options_.max_region_bytes); !ok) return ok;
        report_.regions = regions.size();
        report_.notes.push_back("lighting is left for the game to compute");
        if (unbound_vexes) report_.notes.push_back(
            std::format("Java 1.21.4 Anvil omits the summoner of {} vexes", unbound_vexes));
        if (world_.traders.interval != 1200 && &state_ == &world_.level(contracts::DimensionId::overworld))
            report_.notes.emplace_back("The wandering trader minute restarts when the level is loaded.");
        if (world_.insomnia_delay && &state_ == &world_.level(contracts::DimensionId::overworld))
            report_.notes.push_back("Anvil restarts the insomnia countdown");
        if (world_.siege != gameplay::SiegeState{} && &state_ == &world_.level(contracts::DimensionId::overworld))
            report_.notes.push_back("Anvil forgets a zombie siege");
        if (world_.patrol_delay && &state_ == &world_.level(contracts::DimensionId::overworld))
            report_.notes.push_back("Anvil restarts the patrol countdown");
        if (lost_contacts) report_.notes.push_back(
            std::format("Anvil forgets the pending portal contact of {} entities", lost_contacts));
        if (cold_eyes) report_.notes.push_back(
            std::format("Anvil omits the destination, age and return decision of {} eyes of ender", cold_eyes));
        if (cold_display) report_.notes.push_back(
            std::format("Anvil does not persist the interpolation trigger on {} displays", cold_display));
        if (cold_wall) report_.notes.push_back(
            std::format("Anvil restarts attachment checks and 769 omits empty frame rotation and chance for {} wall objects", cold_wall));
        if (cold_fangs) report_.notes.push_back(
            std::format("Anvil stores Warmup but restarts the open animation of {} evoker fangs", cold_fangs));
        if (cold_ominous) report_.notes.push_back(
            std::format("Anvil restarts the original delay of {} ominous item spawners", cold_ominous));
        if (cold_clouds) report_.notes.push_back(
            std::format("Anvil resets the reapplication guards of {} area effect clouds", cold_clouds));
        if (cold_balls) report_.notes.push_back(
            std::format("Anvil resets the previous water contact of {} fireballs", cold_balls));
        if (cold_equipped) report_.notes.push_back(
            std::format("Anvil resets temporary movement or interaction state for {} equipped actors", cold_equipped));
        if (cold_ground) report_.notes.push_back(
            std::format("Anvil resets temporary navigation, combat and action timers for {} ground mobs", cold_ground));
        if (cold_undead) report_.notes.push_back(
            std::format("Anvil resets temporary undead navigation and combat state for {} creatures", cold_undead));
        if (cold_village) report_.notes.push_back(
            std::format("Anvil resets temporary navigation and interaction timers for {} village residents", cold_village));
        if (cold_residents) report_.notes.push_back(
            std::format("Anvil resets navigation, combat and courtship timers for {} cats or witches", cold_residents));
        if (cold_breezes) report_.notes.push_back(
            std::format("Anvil resets transient navigation, sliding and damage guards for {} breezes", cold_breezes));
        if (cold_fliers) report_.notes.push_back(
            std::format("Anvil resets transient flight, attack and damage guards for {} blazes or ghasts", cold_fliers));
        if (cold_endermen) report_.notes.push_back(
            std::format("Anvil resets transient targeting, movement and damage guards for {} endermen", cold_endermen));
        if (cold_drives) report_.notes.push_back(
            std::format("Anvil resets the vertical push and lit flag on load for {} furnace minecarts", cold_drives));
        if (cold_boats) report_.notes.push_back(
            std::format("Anvil resets temporary damage, paddling and submersion on load for {} boats", cold_boats));
        if (cold_carts) report_.notes.push_back(
            std::format("Anvil resets temporary damage and shaking on load for {} minecarts", cold_carts));
        if (cold_fish) report_.notes.push_back(
            std::format("Anvil resets navigation and idle time on load for {} fish", cold_fish));
        if (std::ranges::any_of(state_.chunks, [](const auto& c) { return bool(c.biomes); }))
            report_.notes.push_back("stored biome cells override the dimension's default source");
        else if (biomes_) report_.notes.push_back("biomes follow the selected custom generator");
        else report_.notes.push_back("biomes are written as " + options_.flat_biome);
        if (auto ok = write_data(dir / "data" / "random_sequences.dat", sequences_tag()); !ok) return ok;
        if (!options_.forced_chunks.empty())
            if (auto ok = write_data(dir / "data" / "chunks.dat", forced_chunks_tag()); !ok) return ok;
        if (state_.dimension != contracts::DimensionId::the_nether) {
            const bool end = state_.dimension == contracts::DimensionId::the_end;
            const auto& raids = world_.raids.levels[end];
            if (!raids.empty()) {
                if (!world_.raids.valid()) return std::unexpected("invalid raid state");
                auto root = Tag::compound();
                root.set("data", raid_data::write(raids, bundle_.protocol == 772));
                root.set("DataVersion", Tag::int_(bundle_.data_version));
                if (auto ok = write_data(dir / "data" / (end ? "raids_end.dat" : "raids.dat"), root); !ok)
                    return ok;
                if (std::ranges::any_of(raids.events, [](const auto& r) { return r.spawn || r.celebration; }))
                    report_.notes.push_back("Anvil recomputes raid spawn sites and restarts the celebration clock");
            }
            if (!end && !options_.players && !world_.raids.marks.empty())
                report_.notes.push_back("raid omen positions require player export");
        }
        if (state_.dimension != contracts::DimensionId::overworld) return {};
        if (auto ok = command_data::save(dir / "data", bundle_.data_version, world_.command_storage,
                [](const fs::path& file, std::span<const std::byte> raw) -> std::expected<void, std::string> {
                    const auto bytes = packed_data(raw, file.filename().string());
                    if (!bytes) return std::unexpected(bytes.error());
                    return write_file(file, *bytes);
                }); !ok)
            return ok;
        // Redstone saves structures under names that no file can have.
        contracts::editor::TemplateLibrary written;
        for (const auto& [name, entry] : world_.templates.entries()) {
            const auto skipped = [&](std::string_view reason) {
                report_.notes.push_back(std::format("structure {} was not written: {}", name.substr(0, 80), reason));
            };
            if (!written.writable(name)) {
                skipped("no file can have this name beside the others");
                continue;
            }
            const auto bytes = write_template_file(bundle_, *entry.value);
            if (!bytes) {
                skipped(bytes.error());
                continue;
            }
            if (auto ok = store_template_bytes(dir, name, *bytes); !ok) return ok;
            written.store(name, entry.value);
        }
        if (!world_.scores.empty()) {
            auto root = Tag::compound();
            root.set("data", score_data::write_board(world_.scores.image(), bundle_.protocol == 772));
            root.set("DataVersion", Tag::int_(bundle_.data_version));
            if (auto ok = write_data(dir / "data" / "scoreboard.dat", root); !ok) return ok;
        }
        // Only 1.21.8 omits the default scale and tracking and lock flags.
        if (world_.last_map_id >= 0) {
            auto counts = Tag::compound();
            counts.set("map", Tag::int_(world_.last_map_id));
            auto root = Tag::compound();
            root.set("data", std::move(counts));
            root.set("DataVersion", Tag::int_(bundle_.data_version));
            if (auto ok = write_data(dir / "data" / "idcounts.dat", root); !ok) return ok;
        }
        const bool legacy_maps = bundle_.data_version == 4189;
        for (const auto& map : world_.maps) {
            auto data = Tag::compound();
            data.set("xCenter", Tag::int_(map.x_center));
            data.set("zCenter", Tag::int_(map.z_center));
            data.set("dimension", Tag::string(std::string(contracts::dimension_name(map.dimension))));
            if (legacy_maps || map.scale != 0) data.set("scale", Tag::byte(static_cast<std::int8_t>(map.scale)));
            if (legacy_maps || map.locked) data.set("locked", Tag::boolean(map.locked));
            if (legacy_maps || !map.tracking_position) data.set("trackingPosition", Tag::boolean(map.tracking_position));
            if (legacy_maps || map.unlimited_tracking) data.set("unlimitedTracking", Tag::boolean(map.unlimited_tracking));
            if (legacy_maps || !map.banners.empty()) {
                auto list = Tag::list(TagType::compound);
                for (const auto& pin : map.banners) {
                    auto entry = Tag::compound();
                    entry.set("pos", Tag::int_array({pin.pos.x, pin.pos.y, pin.pos.z}));
                    const auto color = gameplay::banner_color(pin.dye);
                    if (color != "white") entry.set("color", Tag::string(std::string(color)));
                    if (!pin.label.empty()) {
                        auto name = content_.map_name(pin.label);
                        if (!name) return std::unexpected(name.error());
                        entry.set("name", std::move(*name));
                    }
                    list.push(std::move(entry));
                }
                data.set("banners", std::move(list));
            }
            if (legacy_maps || !map.frames.empty()) {
                auto list = Tag::list(TagType::compound);
                for (const auto& frame : map.frames) {
                    auto entry = Tag::compound();
                    entry.set("pos", Tag::int_array({frame.pos.x, frame.pos.y, frame.pos.z}));
                    entry.set("rotation", Tag::int_(frame.angle));
                    entry.set("entity_id", Tag::int_(frame.entity));
                    list.push(std::move(entry));
                }
                data.set("frames", std::move(list));
            }
            std::vector<std::int8_t> colors(map.colors.size());
            for (std::size_t k = 0; k < colors.size(); ++k) colors[k] = static_cast<std::int8_t>(map.colors[k]);
            data.set("colors", Tag::byte_array(std::move(colors)));
            auto root = Tag::compound();
            root.set("data", std::move(data));
            root.set("DataVersion", Tag::int_(bundle_.data_version));
            if (auto ok = write_data(dir / "data" / std::format("map_{}.dat", map.id), root); !ok) return ok;
        }
        std::optional<Tag> embedded;
        if (options_.players) {
            auto ok = players::save(dir, world_.players, bundle_, *options_.players, player_items(content_),
                                    write_player, embedded,
                                    [this](const auto& player) { return write_root_boat(player); }, &world_.raids);
            if (!ok) return ok;
        }
        return write_data(dir / "level.dat", level_tag(std::move(embedded)));
    }

    Tag forced_chunks_tag() const {
        auto data = Tag::compound();
        if (bundle_.data_version == 4189) {
            std::vector<std::int64_t> forced;
            for (auto pos : options_.forced_chunks) {
                const auto bits = (static_cast<std::uint64_t>(pos.z) << 32) | static_cast<std::uint32_t>(pos.x);
                forced.push_back(std::bit_cast<std::int64_t>(bits));
            }
            data.set("Forced", Tag::long_array(std::move(forced)));
        } else {
            auto tickets = Tag::list(TagType::compound);
            for (auto pos : options_.forced_chunks) {
                auto entry = Tag::compound();
                entry.set("chunk_pos", Tag::int_array({pos.x, pos.z}));
                entry.set("level", Tag::int_(31));
                entry.set("type", Tag::string("minecraft:forced"));
                tickets.push(std::move(entry));
            }
            data.set("tickets", std::move(tickets));
        }
        auto root = Tag::compound();
        root.set("data", std::move(data));
        root.set("DataVersion", Tag::int_(bundle_.data_version));
        return root;
    }

    // Version 1.21.4 writes both flags. Version 1.21.8 omits true values.
    Tag sequences_tag() const {
        auto data = Tag::compound();
        data.set("salt", Tag::int_(world_.sequence_settings.salt));
        if (bundle_.protocol == 769 || !world_.sequence_settings.include_world_seed)
            data.set("include_world_seed", Tag::boolean(world_.sequence_settings.include_world_seed));
        if (bundle_.protocol == 769 || !world_.sequence_settings.include_sequence_id)
            data.set("include_sequence_id", Tag::boolean(world_.sequence_settings.include_sequence_id));
        auto sequences = Tag::compound();
        for (const auto& [id, sequence] : state_.sequences) {
            auto entry = Tag::compound();
            entry.set("source", Tag::long_array({static_cast<std::int64_t>(sequence.low()), static_cast<std::int64_t>(sequence.high())}));
            sequences.set(id, std::move(entry));
        }
        data.set("sequences", std::move(sequences));
        auto root = Tag::compound();
        root.set("data", std::move(data));
        root.set("DataVersion", Tag::int_(bundle_.data_version));
        return root;
    }

    // Classify each exported palette entry once.
    struct PaletteEntry {
        protocol::BlockStateInfo info;
        bool surface{}, floor{}, motion{}, no_leaves{};
    };

    struct Heightmaps {
        std::array<std::uint32_t, 256> surface{}, floor{}, motion{}, no_leaves{};

        void add(BlockPos p, int min_y, const PaletteEntry& state) {
            // X varies fastest. Sparse blocks may arrive in any order.
            const auto i = contracts::section_local_index(p) & 255;
            const auto height = static_cast<std::uint32_t>(p.y - min_y + 1);
            if (state.surface) surface[i] = std::max(surface[i], height);
            if (state.floor) floor[i] = std::max(floor[i], height);
            if (state.motion) motion[i] = std::max(motion[i], height);
            if (state.no_leaves) no_leaves[i] = std::max(no_leaves[i], height);
        }

        Tag encode(unsigned height) const {
            const auto bits = std::bit_width(height);
            auto maps = Tag::compound();
            maps.set("WORLD_SURFACE", Tag::long_array(server::pack_entries(surface, bits)));
            maps.set("OCEAN_FLOOR", Tag::long_array(server::pack_entries(floor, bits)));
            maps.set("MOTION_BLOCKING", Tag::long_array(server::pack_entries(motion, bits)));
            maps.set("MOTION_BLOCKING_NO_LEAVES", Tag::long_array(server::pack_entries(no_leaves, bits)));
            return maps;
        }
    };

    Tag chunk_tag(const gameplay::LevelDump::Chunk& chunk, const std::vector<const std::pair<BlockPos, std::uint32_t>*>& blocks,
                  const std::vector<const std::pair<BlockPos, BlockEntity>*>& block_entities,
                  const std::vector<const WorldDump::PendingTick*>& ticks) {
        const auto pos = chunk.pos;
        // Pending ticks in an unloaded column stopped counting down at saved_at.
        const auto clock = chunk.level == gameplay::ChunkLevel::unloaded ? chunk.saved_at : world_.time;
        auto root = Tag::compound();
        const auto min_section = bundle_.shape(state_.dimension).min_y >> 4;
        root.set("DataVersion", Tag::int_(bundle_.data_version));
        root.set("xPos", Tag::int_(pos.x));
        root.set("zPos", Tag::int_(pos.z));
        root.set("yPos", Tag::int_(min_section));
        root.set("Status", Tag::string("minecraft:full"));
        root.set("LastUpdate", Tag::long_(static_cast<std::int64_t>(world_.time)));
        root.set("InhabitedTime", Tag::long_(chunk.inhabited_time));
        root.set("isLightOn", Tag::byte(0));
        const NeighborLookup look = [this](BlockPos p) { return at(p); };
        // Per section, 1 + the index of each block's stored state (with display
        // properties); 0 is air.
        std::map<std::int32_t, std::array<std::int32_t, 4096>> sections;
        Heightmaps maps;
        for (const auto* b : blocks) {
            auto& sec = sections.try_emplace(b->first.y >> 4).first->second;
            const auto s = BlockState::decode(b->second).value();
            const auto id = display_state_id(s, look, b->first);
            sec[contracts::section_local_index(b->first)] = id + 1;
            maps.add(b->first, bundle_.shape(state_.dimension).min_y, infos_[static_cast<std::size_t>(id)]);
        }
        root.set("Heightmaps", maps.encode(static_cast<unsigned>(bundle_.shape(state_.dimension).height)));
        const auto generated = !chunk.biomes && biomes_ ? biomes_->column(pos) : gameplay::BiomeField::Cells{};
        const auto cells = chunk.biomes ? chunk.biomes.cells() : std::span<const std::uint8_t>(generated);
        auto list = Tag::list(TagType::compound);
        for (std::int32_t y = min_section; y < min_section + bundle_.shape(state_.dimension).sections(); ++y) {
            auto section = Tag::compound();
            section.set("Y", Tag::byte(static_cast<std::int8_t>(y)));
            std::array<std::int32_t, 4096> ids{};
            if (const auto it = sections.find(y); it != sections.end()) ids = it->second;
            section.set("block_states", block_states(ids));
            if (chunk.biomes || biomes_) {
                const auto palette = chunk.biomes ? chunk.biomes.palette() : biomes_->palette();
                static constexpr std::array<std::uint8_t, 64> zeros{};
                const auto slice = cells.empty() ? std::span(zeros) :
                    cells.subspan(static_cast<std::size_t>(y - min_section) * 64).first<64>();
                section.set("biomes", biome_section(palette, slice));
            } else {
                auto biomes = Tag::compound();
                auto biome_palette = Tag::list(TagType::string);
                biome_palette.push(Tag::string(options_.flat_biome));
                biomes.set("palette", std::move(biome_palette));
                section.set("biomes", std::move(biomes));
            }
            list.push(std::move(section));
        }
        root.set("sections", std::move(list));
        auto bes = Tag::list(TagType::compound);
        for (const auto* be : block_entities) {
            bes.push(block_entity_tag(be->first, be->second));
            ++report_.block_entities;
        }
        root.set("block_entities", std::move(bes));
        auto block_ticks = Tag::list(TagType::compound), fluid_ticks = Tag::list(TagType::compound);
        std::set<std::tuple<BlockPos, BlockType, std::uint32_t>> checked_ticks;
        std::set<std::pair<BlockPos, std::uint32_t>> checked_fluids;
        // The in-memory snapshot is sorted by execution time. Anvil
        // reconstructs the enqueue serial from the order within each list.
        auto ordered = ticks;
        std::ranges::stable_sort(ordered, {}, [](const auto* t) { return t->tick.suborder; });
        for (const auto* t : ordered) {
            auto tag = Tag::compound();
            const bool fluid = t->list == contracts::TickList::fluid;
            // A precise key survives removal or replacement. Only coarse
            // records still depend on the block at the position.
            const auto here = at(t->tick.pos);
            const auto key = t->tick.registry_target;
            if (!key && !fluid && here.type() != t->tick.block && t->tick.block == BlockType::other) continue;
            // Every delay is a signed Int, including ticks without a registry key.
            const auto due = t->tick.due;
            const bool overflow = due > clock ? due - clock > INT32_MAX
                                              : clock - due > static_cast<contracts::Tick>(INT32_MAX) + 1;
            if (fluid) {
                const bool lava = key ? gameplay::fluid_ticks::is_lava(key)
                                      : t->tick.block == BlockType::other && gameplay::is_lava(here);
                const bool source = key ? key == gameplay::fluid_ticks::water || key == gameplay::fluid_ticks::lava
                                  : lava ? gameplay::is_lava_source(here)
                                         : !here.is(BlockType::water) || (here.level() == 0 && !here.flag());
                if (overflow) {
                    ++refused_["fluid tick delay overflow"];
                    continue;
                }
                const auto identity = lava ? (source ? gameplay::fluid_ticks::lava : gameplay::fluid_ticks::flowing_lava)
                                           : (source ? gameplay::fluid_ticks::water : gameplay::fluid_ticks::flowing_water);
                if (!checked_fluids.emplace(t->tick.pos, identity).second) {
                    ++refused_["duplicate scheduled fluid tick"];
                    continue;
                }
                tag.set("i", Tag::string(lava ? (source ? "minecraft:lava" : "minecraft:flowing_lava")
                                              : (source ? "minecraft:water" : "minecraft:flowing_water")));
            } else {
                const auto name = content_.block_name(key ? BlockState::registered(key)
                    : here.type() == t->tick.block ? here : BlockState::of(t->tick.block));
                const bool leaves = name.ends_with("_leaves");
                if (overflow) {
                    ++refused_[leaves ? "scheduled leaf delay outside the signed Int range" :
                               key ? "registry tick delay overflow" : "block tick delay overflow"];
                    continue;
                }
                if (!checked_ticks.emplace(t->tick.pos, t->tick.block, key).second) {
                    ++refused_[leaves ? "duplicate scheduled leaf tick" :
                               key ? "duplicate scheduled registry tick" : "duplicate scheduled block tick"];
                    continue;
                }
                tag.set("i", Tag::string(name));
            }
            tag.set("p", Tag::int_(t->tick.priority));
            tag.set("t", Tag::int_(static_cast<std::int32_t>(t->tick.due - clock)));
            tag.set("x", Tag::int_(t->tick.pos.x));
            tag.set("y", Tag::int_(t->tick.pos.y));
            tag.set("z", Tag::int_(t->tick.pos.z));
            (fluid ? fluid_ticks : block_ticks).push(std::move(tag));
            ++report_.scheduled_ticks;
        }
        root.set("block_ticks", std::move(block_ticks));
        root.set("fluid_ticks", std::move(fluid_ticks));
        auto post = Tag::list(TagType::list);
        for (std::int32_t i = 0; i < bundle_.shape(state_.dimension).sections(); ++i) post.push(Tag::list(TagType::end));
        root.set("PostProcessing", std::move(post));
        if (chunk.structures) root.set("structures", saved_structures(chunk.structures.bytes()));
        else {
            auto structures = Tag::compound();
            structures.set("References", Tag::compound());
            structures.set("starts", Tag::compound());
            root.set("structures", std::move(structures));
        }
        return root;
    }

    std::int32_t display_state_id(BlockState s, const NeighborLookup& look, BlockPos p) {
        const auto info = content_.info(s, look, p);
        const auto key = notation_key(info);
        if (const auto it = ids_.find(key); it != ids_.end()) return it->second;
        const auto id = static_cast<std::int32_t>(infos_.size());
        const auto block = gameplay::registry::find_block(bundle_.schema.content_release, info.block);
        const auto state = block ? gameplay::registry::state_of(*block, info.properties) : std::nullopt;
        if (!state) ++refused_["unknown heightmap state " + key];
        // A state unavailable in this version displays as ordinary air.
        const bool surface = !s.is_air() && info.block != "minecraft:air";
        infos_.push_back({info, surface, state && gameplay::registry::solid(*state), surface && gameplay::motion_blocking(s),
                          surface && gameplay::motion_blocking_no_leaves(s)});
        ids_.emplace(key, id);
        return id;
    }
    static std::string notation_key(const protocol::BlockStateInfo& info) {
        std::string k(info.block);
        for (const auto& [a, b] : info.properties) k += std::format(",{}={}", a, b);
        return k;
    }

    // A paletted block-state container (see `chunk_tag` for the cell values).
    Tag block_states(const std::array<std::int32_t, 4096>& cells) {
        const auto air = display_state_id(gameplay::blocks::air(), [](BlockPos) { return gameplay::blocks::air(); }, {});
        std::vector<std::int32_t> palette;
        std::unordered_map<std::int32_t, std::uint32_t> index;
        std::array<std::uint32_t, 4096> values{};
        for (std::size_t i = 0; i < 4096; ++i) {
            const auto id = cells[i] == 0 ? air : cells[i] - 1;
            const auto [it, fresh] = index.try_emplace(id, static_cast<std::uint32_t>(palette.size()));
            if (fresh) palette.push_back(id);
            values[i] = it->second;
        }
        auto t = Tag::compound();
        auto list = Tag::list(TagType::compound);
        for (const auto id : palette) list.push(state_tag(infos_[static_cast<std::size_t>(id)].info));
        t.set("palette", std::move(list));
        if (palette.size() > 1) {
            const auto bits = std::max(4u, static_cast<unsigned>(std::bit_width(palette.size() - 1)));
            const auto per_long = 64 / bits;
            std::vector<std::int64_t> data((4096 + per_long - 1) / per_long);
            for (std::size_t i = 0; i < 4096; ++i)
                data[i / per_long] = static_cast<std::int64_t>(static_cast<std::uint64_t>(data[i / per_long]) |
                                                               (static_cast<std::uint64_t>(values[i]) << ((i % per_long) * bits)));
            t.set("data", Tag::long_array(std::move(data)));
        }
        return t;
    }
    Tag inventory_items(const std::vector<contracts::ItemStack>& slots) {
        auto list = Tag::list(TagType::compound);
        for (std::size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].empty()) continue;
            auto item = Tag::compound();
            item.set("Slot", Tag::byte(static_cast<std::int8_t>(i)));
            item.set("id", Tag::string(content_.item_name(slots[i].item)));
            item.set("count", Tag::int_(slots[i].count));
            components(item, slots[i]);
            list.push(std::move(item));
        }
        return list;
    }
    Tag block_entity_tag(BlockPos pos, const BlockEntity& be) {
        if (be.spawner) return spawner_tag(pos, *be.spawner, be.plan, bundle_);
        const auto items = [&](const auto& slots) { return inventory_items(slots); };
        // These blocks keep custom_name inside components, alongside
        // custom_data and any other fields left after placement.
        const auto with_components = [&](Tag box) {
            if (!be.components.empty()) {
                Tag extra;
                if (auto ok = content_.save(be.components, std::nullopt, extra); !ok) ++refused_[ok.error()];
                else box.set("components", std::move(extra));
            }
            return box;
        };
        if (be.program) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_program() ||
                !gameplay::command_cell::mode(at(pos))) throw std::logic_error("invalid command block");
            return command_block_data(*be.program, bundle_.protocol, pos);
        }
        if (be.editor) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_editor() ||
                !gameplay::editor_cell::matches(at(pos), be.editor)) throw std::logic_error("invalid structure or jigsaw block");
            return editor_data(be.editor, bundle_.protocol, pos);
        }
        if (be.trial) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_trial() || !be.bound_protocol(bundle_.protocol)) throw std::logic_error("invalid trial device");
            const auto codec = player_items(content_);
            auto body = write_trial_cell(be.trial, at(pos), false, [&](const contracts::ItemStack& stack) -> std::optional<Tag> {
                auto item = codec.save(stack);
                if (!item) return {};
                return std::move(*item);
            });
            if (!body) throw std::logic_error("cannot encode trial device");
            if (bundle_.protocol == 772) body->set("components", Tag::compound());
            body->set("x", Tag::int_(pos.x));
            body->set("y", Tag::int_(pos.y));
            body->set("z", Tag::int_(pos.z));
            body->set("id", Tag::string(be.trial.vault() ? "minecraft:vault" : "minecraft:trial_spawner"));
            return std::move(*body);
        }
        if (be.conduit) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_conduit() ||
                !gameplay::conduit::block(at(pos))) throw std::logic_error("invalid conduit");
            return with_components(conduit_data(*be.conduit, bundle_.protocol, pos));
        }
        if (be.gateway) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_gateway() ||
                !gameplay::gateway::block(at(pos))) throw std::logic_error("invalid end gateway");
            return gateway_data(*be.gateway, bundle_.protocol, pos);
        }
        if (be.catalyst) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_catalyst() ||
                !gameplay::catalyst::block(at(pos))) throw std::logic_error("invalid sculk catalyst");
            return catalyst_data(*be.catalyst, bundle_.protocol, pos);
        }
        if (be.shrieker) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_shrieker() ||
                !gameplay::vibration::shrieker(at(pos))) throw std::logic_error("invalid shrieker state");
            return shrieker_data(*be.shrieker, bundle_.protocol, pos);
        }
        if (be.sensor) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_sensor() ||
                !gameplay::vibration::sensor(block) || gameplay::vibration::calibrated(block) != be.sensor->calibrated)
                throw std::logic_error("invalid sensor state");
            return with_components(sensor_data(*be.sensor, bundle_.protocol, pos));
        }
        if (be.sign) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules || !be.valid_sign() ||
                !gameplay::is_sign(block) || gameplay::hanging_sign(block) != be.sign->hanging)
                throw std::logic_error("invalid sign state");
            return with_components(sign_data(*be.sign, bundle_.protocol, pos));
        }
        const auto placed_block = [&](BlockState block) {
            auto box = default_block_entity(block.registry_state(), bundle_.schema.content_release);
            box.set("x", Tag::int_(pos.x));
            box.set("y", Tag::int_(pos.y));
            box.set("z", Tag::int_(pos.z));
            return with_components(std::move(box));
        };
        if (be.campfire) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_campfire() || !be.bound_protocol(bundle_.protocol) || !gameplay::is_campfire(block))
                throw std::logic_error("invalid campfire state");
            auto box = placed_block(block);
            auto list = items(be.slots);
            box.set("Items", list.items().empty() ? Tag::list(TagType::end) : std::move(list));
            const auto& times = *be.campfire;
            box.set("CookingTimes", Tag::int_array({times.progress.begin(), times.progress.end()}));
            box.set("CookingTotalTimes", Tag::int_array({times.total.begin(), times.total.end()}));
            return box;
        }
        if (be.hive) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_hive() || !gameplay::hive_block(at(pos)))
                throw std::logic_error("invalid hive");
            auto box = with_components(hive_tag(*be.hive, bundle_.protocol));
            box.set("x", Tag::int_(pos.x));
            box.set("y", Tag::int_(pos.y));
            box.set("z", Tag::int_(pos.z));
            return box;
        }
        if (be.heart) {
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_heart() || !gameplay::heart_block(at(pos)))
                throw std::logic_error("invalid heart");
            auto box = heart_tag(*be.heart, bundle_.protocol);
            box.set("x", Tag::int_(pos.x));
            box.set("y", Tag::int_(pos.y));
            box.set("z", Tag::int_(pos.z));
            return box;
        }
        if (be.treasure) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_treasure() || !be.bound_protocol(bundle_.protocol) || !gameplay::brushable(block))
                throw std::logic_error("invalid brushable block state");
            auto box = placed_block(block);
            if (!be.treasure->table.empty()) {
                box.set("LootTable", Tag::string(be.treasure->table));
                if (be.treasure->seed) box.set("LootTableSeed", Tag::long_(be.treasure->seed));
            } else if (const auto& stack = be.treasure->item; !stack.empty()) {
                auto item = Tag::compound();
                item.set("id", Tag::string(content_.item_name(stack.item)));
                item.set("count", Tag::int_(stack.count));
                components(item, stack);
                box.set("item", std::move(item));
            }
            return box;
        }
        if (be.pot_sherds) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_pot() || !gameplay::is_decorated_pot(block))
                throw std::logic_error("invalid decorated pot state");
            auto box = placed_block(block);
            if (be.loot) {
                box.set("LootTable", Tag::string(std::string(be.loot.id())));
                if (be.loot.seed) box.set("LootTableSeed", Tag::long_(be.loot.seed));
            }
            if (*be.pot_sherds != gameplay::brick_sides) {
                auto faces = Tag::list(TagType::string);
                for (const auto id : *be.pot_sherds) faces.push(Tag::string(content_.item_name(id)));
                box.set("sherds", std::move(faces));
            }
            if (const auto& stack = be.slots.front(); !stack.empty()) {
                auto item = Tag::compound();
                item.set("id", Tag::string(content_.item_name(stack.item)));
                item.set("count", Tag::int_(stack.count));
                components(item, stack);
                box.set("item", std::move(item));
            }
            return box;
        }
        if (be.jukebox_ticks) {
            const auto block = at(pos);
            if (!bundle_.rules || bundle_.rules->id != contracts::portal_rules ||
                !be.valid_jukebox() || !gameplay::jukebox_matches(block, be))
                throw std::logic_error("invalid jukebox state");
            auto box = placed_block(block);
            if (const auto& disc = be.slots.front(); !disc.empty()) {
                auto item = Tag::compound();
                item.set("id", Tag::string(content_.item_name(disc.item)));
                item.set("count", Tag::int_(1));
                components(item, disc);
                box.set("RecordItem", std::move(item));
            }
            if (be.playing()) box.set("ticks_since_song_started", Tag::long_(*be.jukebox_ticks));
            return box;
        }
        auto t = Tag::compound();
        if (be.kind == BlockType::other) {
            // Saved data of a block without rules of its own, as imported, or
            // for one a player placed, what its type saves when just placed.
            protocol::Reader r(be.saved.bytes());
            if (!be.saved.empty()) {
                auto saved = protocol::nbt::read_network(r, {.max_bytes = BlockEntity::max_saved_bytes});
                if (!saved || saved->type() != TagType::compound)
                    throw std::logic_error(std::format("cannot read the saved data of the block entity at {} {} {}", pos.x, pos.y, pos.z));
                t = std::move(*saved);
            } else if (const auto state = at(pos); state.is(BlockType::other)) {
                if (!gameplay::registry::block_entity_type(state.registry_state()).empty())
                    t = default_block_entity(state.registry_state(), bundle_.schema.content_release);
                if (!be.components.empty()) {
                    const auto type = gameplay::registry::block_entity_type(state.registry_state());
                    if (auto ok = content_.save_placed(be.components, type, t); !ok) ++refused_[ok.error()];
                }
            }
            t.set("x", Tag::int_(pos.x));
            t.set("y", Tag::int_(pos.y));
            t.set("z", Tag::int_(pos.z));
            return t;
        }
        const auto inventory = [&] {
            if (be.loot) {
                t.set("LootTable", Tag::string(std::string(be.loot.id())));
                if (be.loot.seed) t.set("LootTableSeed", Tag::long_(be.loot.seed));
            } else t.set("Items", items(be.slots));
        };
        switch (be.kind) {
        case BlockType::chest:
            t.set("id", Tag::string(at(pos).variant() == 1 ? "minecraft:trapped_chest" : "minecraft:chest"));
            inventory();
            break;
        case BlockType::hopper:
            t.set("id", Tag::string("minecraft:hopper"));
            inventory();
            t.set("TransferCooldown", Tag::int_(be.cooldown));
            break;
        case BlockType::chiseled_bookshelf:
            t.set("id", Tag::string("minecraft:chiseled_bookshelf"));
            t.set("Items", items(be.slots));
            t.set("last_interacted_slot", Tag::int_(static_cast<std::int32_t>(be.signal) - 1));
            break;
        case BlockType::shulker_box:
            t.set("id", Tag::string("minecraft:shulker_box"));
            inventory();
            break;
        case BlockType::barrel:
            t.set("id", Tag::string("minecraft:barrel"));
            inventory();
            break;
        case BlockType::dispenser:
            t.set("id", Tag::string(at(pos).variant() == 1 ? "minecraft:dropper" : "minecraft:dispenser"));
            inventory();
            break;
        case BlockType::furnace: {
            constexpr std::array<std::string_view, 3> kinds{"minecraft:furnace", "minecraft:smoker", "minecraft:blast_furnace"};
            t.set("id", Tag::string(std::string(kinds[at(pos).variant() % 3])));
            t.set("Items", items(be.slots));
            auto used = Tag::compound();
            for (const auto& [recipe, count] : be.recipes_used) used.set(recipe, Tag::int_(count));
            t.set("RecipesUsed", std::move(used));
            t.set("cooking_time_spent", Tag::short_(static_cast<std::int16_t>(be.cook_time)));
            t.set("cooking_total_time", Tag::short_(static_cast<std::int16_t>(be.cook_total)));
            t.set("lit_time_remaining", Tag::short_(static_cast<std::int16_t>(be.lit_time)));
            t.set("lit_total_time", Tag::short_(static_cast<std::int16_t>(be.lit_total)));
            break;
        }
        case BlockType::ender_chest: t.set("id", Tag::string("minecraft:ender_chest")); break;
        case BlockType::beacon:
            // Its levels; its powers only when chosen, as the official servers save them.
            t.set("id", Tag::string("minecraft:beacon"));
            t.set("Levels", Tag::int_(be.levels));
            if (be.primary != 0) t.set("primary_effect", Tag::string(std::format("minecraft:{}", gameplay::effects::names()[be.primary - 1])));
            if (be.secondary != 0) t.set("secondary_effect", Tag::string(std::format("minecraft:{}", gameplay::effects::names()[be.secondary - 1])));
            break;
        case BlockType::lectern:
            t.set("id", Tag::string("minecraft:lectern"));
            if (!be.slots.empty() && !be.slots[0].empty()) {
                auto book = Tag::compound();
                book.set("id", Tag::string(content_.item_name(be.slots[0].item)));
                book.set("count", Tag::int_(be.slots[0].count));
                components(book, be.slots[0]);
                t.set("Book", std::move(book));
                t.set("Page", Tag::int_(be.cook_time));
            }
            break;
        case BlockType::brewing_stand:
            t.set("id", Tag::string("minecraft:brewing_stand"));
            t.set("BrewTime", Tag::short_(static_cast<std::int16_t>(be.cook_time)));
            t.set("Fuel", Tag::byte(static_cast<std::int8_t>(be.lit_time)));
            t.set("Items", items(be.slots));
            break;
        case BlockType::crafter: {
            t.set("id", Tag::string("minecraft:crafter"));
            t.set("Items", items(be.slots));
            std::vector<std::int32_t> disabled;
            for (std::int32_t k = 0; k < 9; ++k)
                if (be.disabled >> k & 1) disabled.push_back(k);
            t.set("crafting_ticks_remaining", Tag::int_(be.crafting_ticks));
            t.set("disabled_slots", Tag::int_array(std::move(disabled)));
            t.set("triggered", Tag::int_(at(pos).flag() ? 1 : 0));
            break;
        }
        case BlockType::comparator:
            t.set("id", Tag::string("minecraft:comparator"));
            t.set("OutputSignal", Tag::int_(be.signal));
            break;
        case BlockType::daylight_detector: t.set("id", Tag::string("minecraft:daylight_detector")); break;
        case BlockType::moving_piston: {
            const auto motion = gameplay::Motion::unpack(be.motion);
            t.set("id", Tag::string("minecraft:piston"));
            t.set("blockState", state_tag(content_.info(BlockState::decode(be.moving).value())));
            const auto facing = static_cast<std::int32_t>(motion.facing);
            t.set("facing", bundle_.protocol == 769 ? Tag::int_(facing) : Tag::byte(facing));
            t.set("progress", Tag::float_(static_cast<float>(be.progress) * 0.5f));
            t.set("extending", Tag::boolean(motion.extending));
            t.set("source", Tag::boolean(motion.source));
            break;
        }
        default: break;
        }
        std::optional<Tag> name;
        Tag components;
        // A shelf, lectern, ender chest, comparator or daylight detector
        // keeps custom_name among its components (clicking_keepsakes).
        const bool custom_name = (gameplay::is_container(be.kind) && be.kind != BlockType::chiseled_bookshelf) ||
                                 be.kind == BlockType::beacon;
        if (auto ok = content_.save(be.components, std::nullopt, components, custom_name ? &name : nullptr); !ok)
            ++refused_[ok.error()];
        if (const auto* lock = components.find("minecraft:lock"); lock &&
            (be.kind == BlockType::chest || be.kind == BlockType::beacon) &&
            lock->keys().size() == 1 && child(*lock, "items", TagType::string)) {
            t.set("lock", *lock);
            auto rest = Tag::compound();
            for (std::size_t i = 0; i < components.keys().size(); ++i)
                if (components.keys()[i] != "minecraft:lock") rest.set(components.keys()[i], components.items()[i]);
            components = std::move(rest);
        }
        if (bundle_.protocol != 769 || !components.keys().empty()) t.set("components", std::move(components));
        if (name) t.set("CustomName", std::move(*name));
        t.set("keepPacked", Tag::boolean(false));
        t.set("x", Tag::int_(pos.x));
        t.set("y", Tag::int_(pos.y));
        t.set("z", Tag::int_(pos.z));
        return t;
    }

    // Live player links are validated by the world exporter. Vanilla
    // stores a sole rider's vehicle inside player data, once. A shared
    // camel stays in the region without either player's transient seat.
    static gameplay::Entity unseated(const gameplay::Entity& entity) {
        auto copy = entity;
        if (entity.kind == gameplay::EntityKind::pig && entity.animal().pig.read().rider != contracts::PlayerKey{})
            gameplay::detail::mounts::set_driver(copy, {});
        if (gameplay::equipped_kind(entity.kind) && gameplay::detail::mounts::rideable(entity.kind) &&
            entity.mob().equipped().riders[0] != contracts::PlayerKey{})
            copy.mob().edit_equipped().riders = {};
        return copy;
    }

    std::expected<std::optional<Tag>, std::string> write_root_boat(const gameplay::PlayerInventory& player) {
        if (!world_.entity_namespace || !player.avatar || !bundle_.rules ||
            bundle_.rules->id != contracts::portal_rules)
            return std::unexpected("RootVehicle requires v15 entity identity");
        std::vector<const gameplay::Entity*> group;
        if (!player.saved_boat.empty()) {
            if (!gameplay::detail::boats::valid_parked(player)) return std::unexpected("invalid parked boat");
            for (const auto& e : player.saved_boat) group.push_back(&e);
        } else {
            const auto& live = world_.level(player.avatar->dimension).entities;
            const auto it = std::ranges::lower_bound(live, player.avatar->vehicle, {}, &gameplay::Entity::id);
            if (it == live.end() || it->id != player.avatar->vehicle) return std::unexpected("missing RootVehicle");
            group = gameplay::detail::stacks::whole(*it, live);
        }
        const auto seated = gameplay::detail::stacks::leaving(group);
        if (!seated.carrier) return std::nullopt; // it stays in the world
        const auto pos = contracts::chunk_of(contracts::block_of(group.front()->position));
        const auto region = entity_chunk_tag(pos, group);
        const auto* list = child(region, "Entities", TagType::list);
        if (!list || list->items().size() != 1) return std::unexpected("cannot encode RootVehicle");
        const auto& body = list->items().front();
        const auto& id = seated.carrier->uuid;
        const auto word = [](std::uint64_t v) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(v)); };
        auto root = Tag::compound();
        root.set("Attach", Tag::int_array({word(id.high >> 32), word(id.high), word(id.low >> 32), word(id.low)}));
        root.set("Entity", body);
        return root;
    }

    Tag entity_chunk_tag(ChunkPos pos, const std::vector<const gameplay::Entity*>& entities) {
        auto root = Tag::compound();
        root.set("DataVersion", Tag::int_(bundle_.data_version));
        root.set("Position", Tag::int_array({pos.x, pos.z}));
        auto list = Tag::list(TagType::compound);
        std::map<contracts::EntityId, const gameplay::Entity*> nested;
        for (const auto* body : entities)
            for (const auto rider : gameplay::detail::travel::riders(*body)) nested.emplace(rider, nullptr);
        if (!nested.empty()) {
            for (const auto* body : entities) {
                auto it = nested.find(body->id);
                if (it != nested.end()) it->second = body;
            }
        }
        // A rider in the form of the save, with all that it carries. One that
        // lies over another column than what it rides moves over the middle
        // (`centred`: in any case); its next turn takes it back to its seat.
        const auto ridden = [&](const gameplay::Entity& carrier, contracts::EntityId id, bool centred) {
            std::deque<gameplay::Entity> family;
            std::vector<const gameplay::Entity*> bodies;
            const auto gather = [&](auto& self, contracts::EntityId rider) -> void {
                const auto it = nested.find(rider);
                if (it == nested.end() || !it->second || family.size() > nested.size()) throw std::logic_error("missing rider");
                auto& body = family.emplace_back(*it->second);
                if (centred || contracts::chunk_of(contracts::block_of(body.position)) != pos) {
                    body.position.x = carrier.position.x;
                    body.position.z = carrier.position.z;
                }
                bodies.push_back(&body);
                for (const auto next : gameplay::detail::travel::riders(*it->second)) self(self, next);
            };
            gather(gather, id);
            const auto one = entity_chunk_tag(pos, bodies);
            const auto& saved = one.find("Entities")->items();
            if (saved.size() != 1) throw std::logic_error("missing rider");
            return saved.front();
        };
        for (const auto* e : entities) {
            if (nested.contains(e->id)) continue;
            const auto publish = [&](Tag data) {
                if (!own_attributes::write(data, *e)) ++refused_["attribute without a base"];
                if (const auto& more = e->aboard.read().seats;
                    std::ranges::any_of(more, [](const auto& seat) { return seat.creature.value != 0; })) {
                    const auto* first = data.find("Passengers");
                    auto riders = first ? *first : Tag::list(TagType::compound);
                    for (const auto& seat : more) if (seat.creature.value) riders.push(ridden(*e, seat.creature, false));
                    data.set("Passengers", std::move(riders));
                }
                write_leash(data, *e, bundle_);
                locator::write(data, e->locator.read());
                if (e->gateway_wait) data.set("PortalCooldown", Tag::int_(e->gateway_wait));
                // The other kinds write their own list.
                if (!e->own_tag_slot()) write_entity_tags(data, e->labels);
                if (e->extras.read().active())
                    for (const auto& [name, flag] : extra_fields) if (e->extra(flag)) data.set(std::string(name), Tag::boolean(true));
                list.push(std::move(data));
            };
            if (e->kind == gameplay::EntityKind::ender_dragon) {
                publish(dragon_tag(*e, bundle_));
                ++report_.entities;
                continue;
            }
            if (e->kind == gameplay::EntityKind::end_crystal) {
                publish(crystal_tag(*e, bundle_));
                ++report_.entities;
                continue;
            }
            if (e->directional_projectile() || e->kind == gameplay::EntityKind::area_effect_cloud ||
                e->kind == gameplay::EntityKind::eye_of_ender || e->kind == gameplay::EntityKind::ominous_item_spawner || e->kind == gameplay::EntityKind::evoker_fangs || e->hanging() || e->exhibition() ||
                e->kind == gameplay::EntityKind::firework_rocket || e->kind == gameplay::EntityKind::trident ||
                projectiles::extended_throw(*e) || (e->kind == gameplay::EntityKind::arrow && e->arrow().shot)) {
                auto body = projectiles::write(*e, bundle_, state_.dimension, projectile_stacks(content_));
                if (!body) ++refused_["projectile"];
                else publish(std::move(*body));
                ++report_.entities;
                continue;
            }
            const auto doubles = [](std::initializer_list<double> v) {
                auto l = Tag::list(TagType::double_);
                for (const auto d : v) l.push(Tag::double_(d));
                return l;
            };
            auto t = Tag::compound();
            const bool falling = e->kind == gameplay::EntityKind::falling_block;
            const bool tnt = e->kind == gameplay::EntityKind::primed_tnt;
            t.set("id", Tag::string(std::string(gameplay::entity_kind_name(e->kind))));
            t.set("Pos", doubles({e->position.x, e->position.y, e->position.z}));
            t.set("Motion", doubles({e->velocity.x, e->velocity.y, e->velocity.z}));
            const auto angles = e->kind == gameplay::EntityKind::item ? e->item().rotation : gameplay::ItemRotation{};
            auto rotation = Tag::list(TagType::float_);
            const bool boat = e->kind == gameplay::EntityKind::boat;
            rotation.push(Tag::float_(boat ? e->boat().yaw :
                                      e->kind == gameplay::EntityKind::minecart ? e->minecart().yaw : angles.yaw));
            rotation.push(Tag::float_(boat ? e->boat().fittings.pitch :
                                      e->kind == gameplay::EntityKind::minecart ? e->minecart().pitch : angles.pitch));
            t.set("Rotation", std::move(rotation));
            t.set("OnGround", Tag::boolean(e->on_ground));
            if (bundle_.protocol == 769) t.set("FallDistance", Tag::float_(static_cast<float>(e->fall_distance)));
            else t.set("fall_distance", Tag::double_(e->fall_distance));
            const auto [hi, lo] = world_.entity_namespace ? e->uuid : entity::Uuid{0x43697263756974ULL, e->id.value};
            const auto uuid_tag = [](std::uint64_t high, std::uint64_t low) {
                return Tag::int_array({static_cast<std::int32_t>(high >> 32), static_cast<std::int32_t>(high),
                                       static_cast<std::int32_t>(low >> 32), static_cast<std::int32_t>(low)});
            };
            const auto write_uuid = [&] { t.set("UUID", uuid_tag(hi, lo)); };
            if (gameplay::animal_species(e->kind) || e->kind == gameplay::EntityKind::endermite ||
                hostile_living::supported_kind(*e) || e->fish_family() || e->village_family() || e->undead_family() ||
                gameplay::equipped_kind(e->kind)) {
                if (gameplay::equipped_kind(e->kind)) {
                    if (!equipped::write(t, unseated(*e), bundle_, state_.dimension, living_stacks(content_)))
                        throw std::logic_error("equipped actor changed during export");
                    if (const auto id = e->jockey(); id.value) {
                        const auto* rider = nested.at(id);
                        if (!rider || !gameplay::detail::mounts::valid_jockey(*e, *rider)) throw std::logic_error("invalid rider");
                        t.set("Passengers", Tag::list(TagType::compound)).push(ridden(*e, id, false));
                    }
                } else if (e->village_family()) {
                    if (!village::write(t, *e, bundle_, state_.dimension, living_stacks(content_)))
                        throw std::logic_error("village resident changed during export");
                } else if (e->undead_family()) {
                    if (!undead::write(t, *e, bundle_, state_.dimension, living_stacks(content_)))
                        throw std::logic_error("undead creature changed during export");
                } else if (hostile_living::supported_kind(*e)) {
                    hostile_living::write(t, *e, bundle_);
                    if (e->kind == gameplay::EntityKind::witch && state_.dimension != contracts::DimensionId::the_nether) {
                        const auto& level = world_.raids.levels[state_.dimension == contracts::DimensionId::the_end];
                        const contracts::PlayerKey key{e->uuid.high, e->uuid.low};
                        for (const auto& r : level.events) {
                            const auto found = std::ranges::find(r.members, key, &gameplay::RaidMember::uuid);
                            if (found == r.members.end()) continue;
                            t.set("RaidId", Tag::int_(r.id));
                            t.set("Wave", Tag::int_(found->wave));
                            break;
                        }
                    }
                } else if (e->fish_family()) fish::write(t, *e, bundle_);
                else if (!livestock::write(t, *e, bundle_, living_stacks(content_))) ++refused_["animal equipment"];
                if (!write_animal_name(content_, t, *e)) ++refused_["animal name"];
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (e->kind == gameplay::EntityKind::minecart || e->kind == gameplay::EntityKind::boat) {
                const auto cart = e->kind == gameplay::EntityKind::minecart && world_.entity_namespace &&
                    bundle_.rules && bundle_.rules->id == contracts::portal_rules;
                if (cart) {
                    const auto& data = e->minecart().load;
                    t.set("id", Tag::string(std::string(cart_data::id(data.type()))));
                    t.set("FlippedRotation", Tag::boolean(e->minecart().flipped));
                    t.set("HasTicked", Tag::boolean(e->tick_count != 0));
                    if (data && !data->name.empty()) {
                        const auto name = saved_animal_name(content_, data->name);
                        if (!name) throw std::logic_error("invalid minecart name");
                        t.set("CustomName", *name);
                    }
                    if (data.type() == gameplay::CartType::hopper) t.set("Enabled", Tag::boolean(!data->disabled));
                    if (data && !data->slots.empty() && !data->loot) t.set("Items", inventory_items(data->slots));
                    if (data && data->cage) cart_data::save_cage(t, *data->cage);
                    if (data) cart_data::save_device(t, data->device, bundle_.protocol);
                }
                const bool boat_io = boat && world_.entity_namespace && bundle_.rules &&
                                     bundle_.rules->id == contracts::portal_rules;
                if (boat_io || e->kind == gameplay::EntityKind::minecart) {
                    if (const auto& load = e->vehicle_load(); load && load->loot) {
                        t.set("LootTable", Tag::string(load->loot.key));
                        if (load->loot.seed) t.set("LootTableSeed", Tag::long_(load->loot.seed));
                    }
                }
                if (boat) t.set("id", Tag::string(std::string(gameplay::boat_name(e->boat()))));
                if (boat_io) {
                    const auto& b = e->boat();
                    const auto& h = b.fittings;
                    if (h.no_gravity) t.set("NoGravity", Tag::boolean(true));
                    if (h.silent) t.set("Silent", Tag::boolean(true));
                    if (h.glowing) t.set("Glowing", Tag::boolean(true));
                    if (h.name_visible) t.set("CustomNameVisible", Tag::boolean(true));
                    if (b.load && !b.load->name.empty()) t.set("CustomName", *saved_animal_name(content_, b.load->name));
                    if (b.chest() && !b.load->loot) t.set("Items", inventory_items(b.load->slots));
                }
                if (boat_io || cart) {
                    auto seats = Tag::list(TagType::compound);
                    for (const auto& seat : e->vehicle_ride().read().seats) {
                        if (!seat.creature.value) continue;
                        const auto* rider = nested.at(seat.creature);
                        if (!rider || rider->is_vehicle())
                            throw std::logic_error("invalid boat passenger");
                        seats.push(ridden(*e, seat.creature, true));
                    }
                    if (!seats.items().empty()) t.set("Passengers", std::move(seats));
                }
                t.set("Air", Tag::short_(300));
                t.set("Fire", Tag::short_(boat_io ? (bundle_.protocol == 772 || e->boat().fittings.fresh_fire ? 0 : -1)
                                                   : cart && (bundle_.protocol == 772 || !e->tick_count) ? 0 : -1));
                t.set("Invulnerable", Tag::boolean(boat_io && e->boat().fittings.invulnerable));
                t.set("PortalCooldown", Tag::int_(0));
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (e->kind == gameplay::EntityKind::experience_orb) {
                // As the target versions save a summoned orb: 1.21.4 writes
                // its health as 0 and its fire as -1.
                const bool older = bundle_.schema.content_release == "1.21.4";
                t.set("Value", Tag::short_(static_cast<std::int16_t>(std::clamp(e->orb().experience, -32768, 32767))));
                t.set("Count", Tag::int_(e->orb().orbs));
                t.set("Age", Tag::short_(static_cast<std::int16_t>(e->orb().age)));
                t.set("Health", Tag::short_(static_cast<std::int16_t>(older ? 0 : e->orb().health)));
                t.set("Air", Tag::short_(300));
                t.set("Fire", Tag::short_(static_cast<std::int16_t>(older ? -1 : 0)));
                t.set("Invulnerable", Tag::boolean(false));
                t.set("PortalCooldown", Tag::int_(0));
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (e->kind == gameplay::EntityKind::arrow || e->kind == gameplay::EntityKind::snowball) {
                // As the target versions save a summoned arrow or snowball.
                if (e->kind == gameplay::EntityKind::arrow) {
                    t.set("life", Tag::short_(static_cast<std::int16_t>(e->arrow().life)));
                    t.set("inGround", Tag::boolean(e->arrow().in_ground));
                    t.set("shake", Tag::byte(0));
                    t.set("pickup", Tag::byte(0));
                    t.set("crit", Tag::boolean(false));
                    t.set("damage", Tag::double_(2.0));
                    t.set("PierceLevel", Tag::byte(0));
                    auto item = Tag::compound();
                    item.set("id", Tag::string("minecraft:arrow"));
                    item.set("count", Tag::int_(1));
                    t.set("item", std::move(item));
                }
                t.set("Air", Tag::short_(300));
                t.set("Fire", Tag::short_(static_cast<std::int16_t>(e->kind == gameplay::EntityKind::arrow && e->arrow().fire > 0 ? e->arrow().fire : -1)));
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (tnt) {
                // As the target versions save TNT primed by redstone.
                t.set("fuse", Tag::short_(static_cast<std::int16_t>(std::clamp(e->tnt().fuse, -32768, 32767))));
                if (const auto by = e->tnt().lit_by; by != entity::Uuid{}) t.set("owner", uuid_tag(by.high, by.low));
                if (const auto block = gameplay::registry::find_block(bundle_.schema.content_release, "tnt"))
                    t.set("block_state", state_tag(content_.info(BlockState::registered(gameplay::registry::block(*block).default_state))));
                t.set("explosion_power", Tag::float_(4.0f));
                t.set("Air", Tag::short_(300));
                t.set("Fire", Tag::short_(-1));
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (falling) {
                // As the target versions save a falling block of sand or gravel.
                t.set("BlockState", state_tag(content_.info(e->falling().carried)));
                t.set("Time", Tag::int_(static_cast<std::int32_t>(std::min<std::uint32_t>(e->falling().fall_time, INT32_MAX))));
                t.set("DropItem", Tag::boolean(e->falling().drop_item));
                t.set("HurtEntities", Tag::boolean(false));
                t.set("FallHurtMax", Tag::int_(40));
                t.set("FallHurtAmount", Tag::float_(0.0f));
                t.set("CancelDrop", Tag::boolean(e->falling().cancel_drop));
                t.set("Air", Tag::short_(300));
                t.set("Fire", Tag::short_(-1));
                write_uuid();
                publish(std::move(t));
                ++report_.entities;
                continue;
            }
            if (const auto owner = e->item_owner()) t.set("Owner", uuid_tag(owner->hi, owner->lo));
            if (const auto source = e->item_thrower()) t.set("Thrower", uuid_tag(source->high, source->low));
            if (e->item().no_gravity) t.set("NoGravity", Tag::boolean(true));
            t.set("Age", Tag::short_(static_cast<std::int16_t>(std::min(e->item().age, gameplay::item_despawn_age))));
            t.set("Health", Tag::short_(static_cast<std::int16_t>(e->item().health)));
            t.set("PickupDelay", Tag::short_(static_cast<std::int16_t>(e->item().pickup_delay)));
            t.set("Air", Tag::short_(300));
            t.set("Fire", Tag::short_(static_cast<std::int16_t>(e->item().fire)));
            t.set("Invulnerable", Tag::boolean(false));
            t.set("PortalCooldown", Tag::int_(e->item().portal.cooldown));
            write_uuid();
            auto item = Tag::compound();
            item.set("id", Tag::string(content_.item_name(e->item().stack.item)));
            item.set("count", Tag::int_(e->item().stack.count));
            components(item, e->item().stack);
            t.set("Item", std::move(item));
            publish(std::move(t));
            ++report_.entities;
        }
        root.set("Entities", std::move(list));
        return root;
    }

    Tag level_tag(std::optional<Tag> embedded) const {
        auto data = Tag::compound();
        if (embedded) data.set("Player", std::move(*embedded));
        if (!world_.bossbars.empty())
            data.set("CustomBossEvents", score_data::write_bars(world_.bossbars.image(), bundle_.protocol == 772));
        data.set("DataVersion", Tag::int_(bundle_.data_version));
        data.set("version", Tag::int_(level_dat_version));
        auto version = Tag::compound();
        version.set("Id", Tag::int_(bundle_.data_version));
        version.set("Name", Tag::string(std::string(bundle_.game_version)));
        version.set("Series", Tag::string("main"));
        version.set("Snapshot", Tag::boolean(false));
        data.set("Version", std::move(version));
        data.set("LevelName", Tag::string(options_.level_name));
        data.set("Time", Tag::long_(static_cast<std::int64_t>(world_.time)));
        data.set("DayTime", Tag::long_(world_.day_time));
        // The official servers write the list even when it is empty.
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules)
            data.set("ScheduledEvents", write_schedule(world_.schedule));
        if (bundle_.rules && bundle_.rules->id == contracts::portal_rules) {
            const auto& timer = world_.traders;
            data.set("WanderingTraderSpawnDelay",Tag::int_(timer.delay));
            data.set("WanderingTraderSpawnChance",Tag::int_(timer.chance));
            if (timer.last != entity::Uuid{}) data.set("WanderingTraderId",end_actor_id(timer.last));
            const auto& border = world_.border;
            data.set("BorderCenterX", Tag::double_(border.x));
            data.set("BorderCenterZ", Tag::double_(border.z));
            data.set("BorderSize", Tag::double_(border.size()));
            data.set("BorderSizeLerpTime", Tag::long_(border.left()));
            data.set("BorderSizeLerpTarget", Tag::double_(border.to));
            data.set("BorderSafeZone", Tag::double_(border.buffer));
            data.set("BorderDamagePerBlock", Tag::double_(border.damage));
            data.set("BorderWarningBlocks", Tag::double_(border.warning_blocks));
            data.set("BorderWarningTime", Tag::double_(border.warning_seconds));
        }
        data.set("clearWeatherTime", Tag::int_(world_.weather.clear_time));
        data.set("rainTime", Tag::int_(world_.weather.rain_time));
        data.set("thunderTime", Tag::int_(world_.weather.thunder_time));
        data.set("raining", Tag::boolean(world_.weather.raining));
        data.set("thundering", Tag::boolean(world_.weather.thundering));
        auto rules = Tag::compound();
        for (const auto& rule : bundle_.schema.game_rules) {
            if (!gameplay::game_rule_enabled(rule, report_.experiment && data::selects_experiment(report_.experiment->name, "minecart_improvements")))
                continue;
            const auto v = gameplay::game_rule_value(bundle_, world_.game_rules, rule.name);
            rules.set(std::string(rule.name),
                      Tag::string(rule.type == contracts::GameRuleType::boolean ? (v != 0 ? "true" : "false") : std::to_string(v)));
        }
        data.set("GameRules", std::move(rules));
        data.set("GameType", Tag::int_(world_.default_game_mode.value_or(1)));
        data.set("allowCommands", Tag::boolean(true));
        data.set("hardcore", Tag::boolean(world_.host_rules.hardcore));
        data.set("initialized", Tag::boolean(true));
        data.set("Difficulty", Tag::byte(static_cast<std::int8_t>(world_.difficulty)));
        const auto& home = world_.world_spawn;
        const auto feet = home ? home->position : contracts::BlockPos{options_.spawn.x, options_.spawn.y + 1, options_.spawn.z};
        data.set("SpawnX", Tag::int_(feet.x));
        data.set("SpawnY", Tag::int_(feet.y));
        data.set("SpawnZ", Tag::int_(feet.z));
        data.set("SpawnAngle", Tag::float_(home ? home->angle : options_.spawn_angle));
        auto packs = Tag::compound();
        const auto selected = external_ ? external_->entry() : report_.experiment ? report_.experiment->name : std::string{};
        packs.set("Enabled", pack_list(selected, true));
        packs.set("Disabled", pack_list(selected, false, options_.bonus_chest || (external_ && external_->vanilla())));
        data.set("DataPacks", std::move(packs));
        if (report_.experiment) data.set("enabled_features", feature_list(selected));
        data.set("WorldGenSettings", external_ ? external_->generator(options_.seed, options_.bonus_chest, options_.structures)
                                                : flat_generator(bundle_.world.min_y, options_, false));
        data.set("DragonFight", save_end_fight(world_.end_fight, bundle_.protocol != 769));
        auto root = Tag::compound();
        root.set("Data", std::move(data));
        return root;
    }

    // The overworld uses supplied layers, empty terrain or the legacy floor.
    // The other dimensions use their presets.
    const WorldDump& world_;
    const gameplay::LevelDump& state_;
    const contracts::VersionBundle& bundle_;
    ExportOptions options_;
    Content content_;
    const WorldgenSource* external_;
    gameplay::BiomeField::Handle biomes_;
    std::map<BlockPos, BlockState> blocks_;
    std::vector<PaletteEntry> infos_;
    std::unordered_map<std::string, std::int32_t> ids_;
    ExportReport report_;
    std::map<std::string, std::size_t> refused_;
    void components(Tag& item, const contracts::ItemStack& stack) {
        if (auto ok = content_.set_components(item, stack); !ok) ++refused_[ok.error()];
    }
};

} // namespace

Tag default_block_entity(std::uint32_t state, std::string_view release) {
    const auto type = gameplay::registry::block_entity_type(state);
    const auto block = gameplay::registry::block_of(state);
    const auto name = block ? gameplay::registry::game_name(*block) : std::string_view{};
    auto t = Tag::compound();
    t.set("id", Tag::string("minecraft:" + std::string(type)));
    if (release != "1.21.4") t.set("components", Tag::compound());
    const auto is = [&](std::initializer_list<std::string_view> kinds) { return std::ranges::find(kinds, type) != kinds.end(); };
    if (is({"dispenser", "dropper", "chest", "trapped_chest", "furnace", "smoker", "blast_furnace", "brewing_stand", "hopper", "barrel",
            "chiseled_bookshelf", "campfire", "crafter"}))
        t.set("Items", Tag::list(TagType::end));
    if (is({"furnace", "smoker", "blast_furnace"})) {
        t.set("RecipesUsed", Tag::compound());
        for (const auto* field : {"cooking_time_spent", "cooking_total_time", "lit_time_remaining", "lit_total_time"}) t.set(field, Tag::short_(0));
    }
    // Sign texts: empty lines, plain strings from 1.21.5, JSON text before.
    if (is({"sign", "hanging_sign"})) {
        for (const auto* side : {"front_text", "back_text"}) {
            auto text = Tag::compound();
            text.set("color", Tag::string("black"));
            text.set("has_glowing_text", Tag::byte(0));
            auto lines = Tag::list(TagType::string);
            for (int i = 0; i < 4; ++i) lines.push(Tag::string(release == "1.21.4" ? "\"\"" : ""));
            text.set("messages", std::move(lines));
            t.set(side, std::move(text));
        }
        t.set("is_waxed", Tag::byte(0));
    }
    if (type == "chiseled_bookshelf") t.set("last_interacted_slot", Tag::int_(-1));
    if (type == "mob_spawner") {
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, std::int16_t>>{
                 {"Delay", 20}, {"MaxNearbyEntities", 6}, {"MaxSpawnDelay", 800}, {"MinSpawnDelay", 200}, {"RequiredPlayerRange", 16},
                 {"SpawnCount", 4}, {"SpawnRange", 4}})
            t.set(field, Tag::short_(value));
        t.set("SpawnPotentials", Tag::list(TagType::end));
    }
    if (type == "brewing_stand") {
        t.set("BrewTime", Tag::short_(0));
        t.set("Fuel", Tag::byte(0));
    }
    if (type == "beacon") t.set("Levels", Tag::int_(0));
    if (type == "comparator") t.set("OutputSignal", Tag::int_(0));
    if (type == "hopper") t.set("TransferCooldown", Tag::int_(-1));
    if (type == "end_gateway") t.set("Age", Tag::long_(0));
    if (type == "campfire") {
        t.set("CookingTimes", Tag::int_array({0, 0, 0, 0}));
        t.set("CookingTotalTimes", Tag::int_array({0, 0, 0, 0}));
    }
    if (type == "beehive") t.set("bees", Tag::list(TagType::end));
    if (type == "sculk_catalyst") t.set("cursors", Tag::list(TagType::end));
    const auto listener = [] {
        auto selector = Tag::compound();
        selector.set("tick", Tag::long_(-1));
        auto l = Tag::compound();
        l.set("event_delay", Tag::int_(0));
        l.set("selector", std::move(selector));
        return l;
    };
    if (is({"sculk_sensor", "calibrated_sculk_sensor"})) {
        t.set("last_vibration_frequency", Tag::int_(0));
        t.set("listener", listener());
    }
    if (type == "sculk_shrieker") {
        t.set("listener", listener());
        t.set("warning_level", Tag::int_(0));
    }
    if (type == "crafter") {
        t.set("crafting_ticks_remaining", Tag::int_(0));
        t.set("disabled_slots", Tag::int_array({}));
        t.set("triggered", Tag::int_(0));
    }
    if (type == "vault") {
        auto key = Tag::compound();
        key.set("count", Tag::int_(1));
        key.set("id", Tag::string("minecraft:trial_key"));
        auto config = Tag::compound();
        config.set("key_item", std::move(key));
        t.set("config", std::move(config));
        t.set("server_data", Tag::compound());
        t.set("shared_data", Tag::compound());
    }
    if (type == "command_block") {
        t.set("Command", Tag::string(""));
        t.set("SuccessCount", Tag::int_(0));
        t.set("TrackOutput", Tag::byte(1));
        t.set("UpdateLastExecution", Tag::byte(1));
        t.set("auto", Tag::byte(name == "chain_command_block" ? 1 : 0)); // chain command blocks start always active
        t.set("conditionMet", Tag::byte(0));
        t.set("powered", Tag::byte(0));
    }
    if (type == "structure_block") {
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"author", ""}, {"metadata", ""}, {"mirror", "NONE"}, {"mode", "LOAD"}, {"name", ""}, {"rotation", "NONE"}})
            t.set(field, Tag::string(value));
        t.set("ignoreEntities", Tag::byte(1));
        t.set("integrity", Tag::float_(1.0f));
        for (const auto* field : {"posX", "posZ", "sizeX", "sizeY", "sizeZ"}) t.set(field, Tag::int_(0));
        t.set("posY", Tag::int_(1));
        for (const auto* field : {"powered", "showair"}) t.set(field, Tag::byte(0));
        t.set("showboundingbox", Tag::byte(1));
        t.set("seed", Tag::long_(0));
        if (release != "1.21.4") t.set("strict", Tag::byte(0));
    }
    if (type == "jigsaw") {
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"final_state", "minecraft:air"}, {"joint", "rollable"}, {"name", "minecraft:empty"}, {"pool", "minecraft:empty"},
                 {"target", "minecraft:empty"}})
            t.set(field, Tag::string(value));
        t.set("placement_priority", Tag::int_(0));
        t.set("selection_priority", Tag::int_(0));
    }
    if (type == "test_block") {
        t.set("message", Tag::string(""));
        t.set("mode", Tag::string("start"));
        t.set("powered", Tag::byte(0));
    }
    if (type == "test_instance_block") {
        auto data = Tag::compound();
        data.set("ignore_entities", Tag::byte(0));
        data.set("rotation", Tag::string("none"));
        data.set("size", Tag::int_array({0, 0, 0}));
        data.set("status", Tag::string("cleared"));
        t.set("data", std::move(data));
    }
    return t;
}

std::expected<gameplay::Entity, std::string> read_entity(const contracts::VersionBundle& bundle,
                                                         const std::optional<protocol::ComponentContext>& components,
                                                         contracts::DimensionId level, Tag saved, std::uint64_t now,
                                                         const std::function<std::optional<bool>(entity::Uuid)>& known_player, bool leave_raid) {
    ImportOptions options;
    options.known_player = known_player;
    options.components = components;
    options.entity_namespace = entity::Uuid{1, 1};
    try {
        return Importer(bundle, options).actor(std::move(saved), level, now, leave_raid);
    } catch (const std::exception& e) {
        return std::unexpected(std::string(e.what()));
    }
}

std::expected<BlockEntity, std::string> read_block_data(const contracts::VersionBundle& bundle,
                                                        const std::optional<protocol::ComponentContext>& components,
                                                        BlockState state, Tag saved, const gameplay::GameData* loot) {
    ImportOptions options;
    options.components = components;
    options.entity_namespace = entity::Uuid{1, 1};
    options.loot_data = loot;
    options.read_mob_spawners = true;
    try {
        return Importer(bundle, options).contents(std::move(saved), state);
    } catch (const std::exception& e) {
        return std::unexpected(std::string(e.what()));
    }
}

std::expected<Tag, std::string> write_block_data(const contracts::VersionBundle& bundle,
                                                 const std::optional<protocol::ComponentContext>& components,
                                                 BlockState state, const BlockEntity& contents) {
    WorldDump world;
    ExportOptions options;
    options.components = components;
    try {
        return Exporter(world, bundle, options, {}, nullptr).contents(state, contents);
    } catch (const std::exception& e) {
        return std::unexpected(std::string(e.what()));
    }
}

std::expected<Tag, std::string> write_entity(const contracts::VersionBundle& bundle,
                                             const std::optional<protocol::ComponentContext>& components,
                                             contracts::DimensionId level, const std::vector<const gameplay::Entity*>& group) {
    WorldDump world;
    world.entity_namespace = entity::Uuid{1, 1};
    ExportOptions options;
    options.components = components;
    options.expected_entity_namespace = world.entity_namespace;
    try {
        return Exporter(world, bundle, options, {}, nullptr, level).actor(group);
    } catch (const std::exception& e) {
        return std::unexpected(std::string(e.what()));
    }
}

std::string loss_text(const ImportLoss& loss) {
    std::string out = loss.place;
    if (!loss.name.empty()) out += (out.empty() ? "" : ", ") + loss.name;
    if (!out.empty()) out += ": ";
    out += loss.kind;
    if (loss.count != 1) out += std::format(" x{}", loss.count);
    if (!loss.detail.empty()) out += " (" + loss.detail + ")";
    for (auto& c : out)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return out;
}

std::expected<ImportResult, std::string> import_world(const fs::path& source, const contracts::VersionBundle& bundle,
                                                      const ImportOptions& options) {
    try {
        return Importer(bundle, options).run(source);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

std::expected<ImportResult, std::string> import_pack_world(
    const fs::path& source, const contracts::VersionBundle& bundle, const WorldgenSource& preset,
    const ImportOptions& options) {
    try {
        if (!preset.experiment().empty()) return std::unexpected("import requires the matching prepared experiment");
        if (preset.has_dimensions() && !options.read_dimensions)
            return std::unexpected("multi-dimension preset requires dimension import");
        return Importer(bundle, options, {}, &preset).run(source);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

// One item that Anvil cannot hold does not stop the export of a world. This
// gives a copy of the state without what cannot be saved of each such item,
// and a note with its place, or nothing when every item can be saved.
static std::optional<WorldDump> mend_items(const WorldDump& state, const contracts::VersionBundle& bundle,
                                           const ExportOptions& options, std::vector<std::string>& notes) {
    const Content content(bundle, options.components);
    std::optional<WorldDump> out;
    const auto note = [&](const std::string& where, const std::string& what, const std::vector<std::string>& lost) {
        std::string list;
        for (const auto& entry : lost) list += (list.empty() ? "" : "; ") + entry;
        notes.push_back(std::format("{}: {} written without {}", where, what, list));
    };
    const auto mender = [&](std::string place) {
        return [&, place = std::move(place)](contracts::ItemStack& stack, bool loose, const std::string& where) {
            std::vector<std::string> lost;
            auto good = content.mend(stack, {.loose_count = loose}, max_item_depth, lost);
            if (lost.empty()) return false;
            note(place + ", " + where, content.item_name(stack.item), lost);
            stack = std::move(good);
            return true;
        };
    };
    const auto edit = [&]() -> WorldDump& {
        if (!out) out = state;
        return *out;
    };
    for (std::size_t l = 0; l < state.levels.size(); ++l) {
        const auto& level = state.levels[l];
        const std::string dimension(contracts::dimension_name(level.dimension));
        for (std::size_t i = 0; i < level.block_entities.size(); ++i) {
            const auto& [pos, be] = level.block_entities[i];
            if (be.components.empty() && be.slots.empty() && !be.treasure && !be.trial) continue;
            const auto place = std::format("{} block {} {} {}", dimension, pos.x, pos.y, pos.z);
            auto copy = be;
            bool changed = item_walk::block(copy, mender(place));
            std::vector<std::string> lost;
            auto components = content.mend(be.components, lost);
            if (!lost.empty()) {
                note(place, "block entity", lost);
                copy.components = std::move(components);
                changed = true;
            }
            if (changed) edit().levels[l].block_entities[i].second = std::move(copy);
        }
        std::vector<ChunkPos> columns;
        for (const auto& chunk : level.chunks) columns.push_back(chunk.pos);
        std::ranges::sort(columns);
        for (std::size_t i = 0; i < level.entities.size(); ++i) {
            const auto& e = level.entities[i];
            auto copy = e;
            // It comes back into a chunk that has just loaded again: the file
            // holds it there. Loading restarts what a block holds back.
            const auto home = contracts::chunk_of(contracts::block_of(e.position));
            const bool live = e.contact.present() || (e.returns && std::ranges::binary_search(columns, home));
            if (live) {
                copy.contact = {};
                if (std::ranges::binary_search(columns, home)) copy.returns = 0;
            }
            if (item_walk::entity(copy, mender(std::format("{} {} {} at {:.2f} {:.2f} {:.2f}", dimension,
                    gameplay::entity_kind_name(e.kind), e.uuid.text(), e.position.x, e.position.y, e.position.z))) || live)
                edit().levels[l].entities[i] = std::move(copy);
        }
        // The official servers do not save a bolt either.
        const auto bolt = [](const auto& e) { return e.kind == gameplay::EntityKind::lightning_bolt; };
        if (const auto n = std::ranges::count_if(level.entities, bolt)) {
            std::erase_if(edit().levels[l].entities, bolt);
            notes.push_back(std::format("Anvil does not hold lightning; {} bolts in {} are left out", n, dimension));
        }
    }
    if (options.players)
        for (std::size_t i = 0; i < state.players.size(); ++i) {
            auto copy = state.players[i];
            if (item_walk::player(copy, mender("player " + contracts::uuid_text(copy.player.hi, copy.player.lo))))
                edit().players[i] = std::move(copy);
        }
    return out;
}

static std::expected<ExportReport, std::string> export_checked(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle, const fs::path& target,
    const ExportOptions& options, std::optional<ExperimentIdentity> experiment,
    const WorldgenSource* external = nullptr) {
    try {
        for (const auto& [key, value] : state.game_rules)
            if (!gameplay::check_game_rule(bundle, {key, value}, experiment && data::selects_experiment(experiment->name, "minecart_improvements")))
                return std::unexpected(std::format("cannot export unsupported game rule {}", key));
        if (state.has_entity_identity() || options.expected_entity_namespace) {
            if (!state.entity_namespace || state.entity_namespace != options.expected_entity_namespace)
                return std::unexpected("persistent entity export requires the matching world namespace");
            if (auto valid = entity::restore_occupied_uuids(state); !valid) return std::unexpected(valid.error());
            for (const auto& level : state.levels)
                for (const auto& e : level.entities)
                    if (auto fault = gameplay::entity_payload_fault(e)) return std::unexpected(std::string(*fault));
        }
        std::vector<std::string> notes;
        const auto mended = mend_items(state, bundle, options, notes);
        auto report = Exporter(mended ? *mended : state, bundle, options, std::move(experiment), external).run(target);
        if (report) report->notes.insert(report->notes.end(), std::make_move_iterator(notes.begin()), std::make_move_iterator(notes.end()));
        return report;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

static std::expected<ExportReport, std::string> export_generator(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle, const fs::path& target,
    const WorldgenSource& preset, const ExportOptions& options, std::optional<ExperimentIdentity> experiment) {
    if (experiment ? preset.experiment() != experiment->name : !preset.experiment().empty())
        return std::unexpected("export requires the matching prepared experiment");
    if (!preset.matches(bundle) || options.void_preset || !options.flat_layers.empty() ||
        options.flat_biome != preset.flat_biome() || !preset.accepts_sets(options.structures) ||
        (bundle.rules->id != contracts::portal_rules &&
         (options.spawn.x || options.spawn.z || std::bit_cast<std::uint32_t>(options.spawn_angle))) ||
        !contracts::within_border(options.spawn) || !std::isfinite(options.spawn_angle) ||
        !bundle.world.contains_y(options.spawn.y) ||
        ((!preset.spatial() || bundle.rules->id != contracts::portal_rules) && !bundle.world.contains_y(options.spawn.y + 2)))
        return std::unexpected("incompatible external generator, spawn or release");
    if (preset.has_dimensions() && !options.write_dimensions)
        return std::unexpected("multi-dimension preset requires dimension export");
    return export_checked(state, bundle, target, options, std::move(experiment), &preset);
}

fs::path export_destination(fs::path requested) {
    while (!requested.has_filename() || requested.filename() == ".") {
        const auto parent = requested.parent_path();
        if (parent.empty() || parent == requested) break;
        requested = parent;
    }
    return requested;
}

std::expected<ExportReport, std::string> export_pack_world(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle, const fs::path& target,
    const WorldgenSource& preset, const ExportOptions& options) {
    return export_generator(state, bundle, target, preset, options, {});
}

std::expected<ExportReport, std::string> export_world(const gameplay::WorldDump& state, const contracts::VersionBundle& bundle,
                                                      const fs::path& target, const ExportOptions& options) {
    return export_checked(state, bundle, target, options, std::nullopt);
}

namespace {
std::expected<ExperimentIdentity, std::string> verified_experiment(const contracts::VersionBundle& bundle, const ServerData& data) {
    const auto known = contracts::BundleRegistry::find(bundle.id);
    const auto same_rule = [](const auto& a, const auto& b) {
        return a.name == b.name && a.type == b.type && a.default_value == b.default_value && a.experimental == b.experimental;
    };
    if (!known || (*known)->protocol != bundle.protocol || (*known)->data_version != bundle.data_version ||
        (*known)->game_version != bundle.game_version || (*known)->schema.registries != bundle.schema.registries ||
        (*known)->schema.content_release != bundle.schema.content_release ||
        (*known)->schema.component_schema != bundle.schema.component_schema ||
        !std::ranges::equal((*known)->schema.game_rules, bundle.schema.game_rules, same_rule) ||
        data.experiment_protocol() != bundle.protocol || data.experiment().empty())
        return std::unexpected("a matching prepared experiment is required");
    try {
        if (data.registry_packets().empty()) return std::unexpected("missing experimental registry definitions");
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
    return ExperimentIdentity{std::string(data.experiment()), data.fingerprint()};
}
} // namespace

std::expected<ImportResult, std::string> import_experimental_world(
    const fs::path& source, const contracts::VersionBundle& bundle, const ServerData& data, const ImportOptions& options, const WorldgenSource* preset) {
    if (options.components) return std::unexpected("the selected experiment supplies the component context");
    auto experiment = verified_experiment(bundle, data);
    if (!experiment) return std::unexpected(experiment.error());
    auto checked = options;
    checked.components = component_context(bundle, data.registries);
    if (preset && (preset->experiment() != experiment->name || !preset->matches(bundle) ||
                   (preset->has_dimensions() && !checked.read_dimensions)))
        return std::unexpected("mismatched experiment, preset or dimensions");
    try {
        return Importer(bundle, checked, std::move(*experiment), preset).run(source);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

std::expected<ExportReport, std::string> export_experimental_world(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle, const fs::path& target,
    const ServerData& data, const ExportOptions& options, const WorldgenSource* preset) {
    if (options.components) return std::unexpected("the selected experiment supplies the component context");
    auto experiment = verified_experiment(bundle, data);
    if (!experiment) return std::unexpected(experiment.error());
    auto checked = options;
    checked.components = component_context(bundle, data.registries);
    if (preset) return export_generator(state, bundle, target, *preset, checked, std::move(*experiment));
    return export_checked(state, bundle, target, checked, std::move(*experiment));
}

} // namespace circuit::server::anvil
