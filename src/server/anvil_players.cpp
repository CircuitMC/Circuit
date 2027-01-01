// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_players.hpp"
#include "anvil_upgrade.hpp"
#include "anvil_nested.hpp"
#include "anvil_seats.hpp"
#include "anvil_knowledge.hpp"
#include "anvil_statistics.hpp"
#include "anvil_player_body.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <map>
#include <set>

namespace circuit::server::anvil::players {
namespace {
namespace fs = std::filesystem;
using Inventory = gameplay::PlayerInventory;
using Files = std::map<std::string, fs::path>;

std::expected<Files, std::string> names(const fs::path& directory, std::string_view expected, std::size_t max, const Lost& lost) {
    Files paths, before;
    const auto status = fs::symlink_status(directory);
    if (!fs::exists(status)) return paths;
    if (!fs::is_directory(status)) return std::unexpected("expected real directory " + directory.string());
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto& path = entry.path();
        const auto strange = [&](const char* why) -> std::expected<void, std::string> {
            if (!lost) return std::unexpected(why + (" " + path.string()));
            lost((directory.filename() / path.filename()).string(), "file that belongs to no player", why);
            return {};
        };
        if (!fs::is_regular_file(entry.symlink_status())) {
            if (auto ok = strange("unexpected link or non-file"); !ok) return std::unexpected(ok.error());
            continue;
        }
        const bool old = expected == ".dat" && path.extension() == ".dat_old";
        if ((!old && path.extension() != expected) || path.stem().string().size() != 36) {
            if (auto ok = strange("unrecognized player file"); !ok) return std::unexpected(ok.error());
            continue;
        }
        if (old) {
            before.emplace(path.stem().string(), path);
            continue;
        }
        if (paths.size() >= max) return std::unexpected("player file count limit exceeded");
        if (!paths.emplace(path.stem().string(), path).second)
            return std::unexpected("duplicate player file " + path.string());
    }
    // The official servers move an unreadable file aside. Until the player is
    // saved again, the copy of the save before is all there is.
    paths.merge(before);
    if (paths.size() > max) return std::unexpected("player file count limit exceeded");
    return paths;
}

std::string name(contracts::PlayerKey player) {
    return contracts::uuid_text(player.hi, player.lo);
}

// Retry only with the standard player health base and without custom
// speed modifiers. The effect reader still checks every vanilla modifier.
bool ordinary_attributes(protocol::nbt::Tag& body, std::vector<std::string>& losses) {
    using namespace protocol::nbt;
    namespace attributes = gameplay::attributes;
    const auto* list = body.find("attributes");
    const auto* health = body.find("Health");
    if (!list || list->type() != TagType::list || list->element() != TagType::compound ||
        list->items().size() > attributes::count + 1 || !health || health->type() != TagType::float_ ||
        !std::isfinite(health->real())) return false;
    auto kept = Tag::list(TagType::compound);
    const auto limit = attributes::base(attributes::Attribute::max_health);
    bool maximum{};
    for (auto field : list->items()) {
        const auto* name = field.find("id");
        if (!name || name->type() != TagType::string) return false;
        if (name->text() == "minecraft:max_health") {
            const auto* base = field.find("base");
            if (!base || base->type() != TagType::double_ || !std::isfinite(base->real())) return false;
            if (base->real() != limit) {
                losses.push_back(std::format("minecraft:max_health ({} read as {})", base->real(), limit));
                field.set("base", Tag::double_(limit));
                maximum = true;
            }
        } else if (name->text() == "minecraft:movement_speed") {
            const auto* changes = field.find("modifiers");
            if (changes && changes->type() == TagType::list && changes->element() == TagType::compound) {
                auto vanilla = Tag::list(TagType::compound);
                for (const auto& change : changes->items()) {
                    const auto* id = change.find("id");
                    if (id && id->type() == TagType::string && !id->text().starts_with("minecraft:"))
                        losses.push_back("minecraft:movement_speed modifier " + id->text());
                    else vanilla.push(change);
                }
                if (vanilla.items().empty() && !changes->items().empty()) {
                    // An attribute without modifiers omits the list. Keep
                    // every other field for the normal attribute checks.
                    auto plain = Tag::compound();
                    for (std::size_t i = 0; i < field.keys().size(); ++i)
                        if (field.keys()[i] != "modifiers") plain.set(field.keys()[i], field.items()[i]);
                    field = std::move(plain);
                } else field.set("modifiers", std::move(vanilla));
            }
        }
        kept.push(std::move(field));
    }
    if (losses.empty()) return false;
    if (maximum && health->real() > limit) {
        losses.push_back(std::format("Health ({} limited to {})", health->real(), limit));
        body.set("Health", Tag::float_(static_cast<float>(limit)));
    }
    body.set("attributes", std::move(kept));
    return true;
}

std::expected<Inventory, std::string> one(std::string_view id, std::span<const std::byte> bytes,
                                         std::optional<std::string_view> progress, const contracts::VersionBundle& bundle,
                                         const PlayerFiles& options, const Items& items, bool embedded, const ReadRoot& read_root, gameplay::RaidState* raids,
                                         const Lost& lost) {
    const auto place = "player " + std::string(id);
    protocol::Reader reader(bytes);
    std::string root_name;
    auto tag = protocol::nbt::read_named(reader, root_name,
        {.max_depth = max_nbt_depth, .max_bytes = bytes.size(), .reject_duplicate_keys = true});
    if (!tag || reader.remaining() || !root_name.empty()) return std::unexpected("invalid player NBT or trailing data");
    if (const auto* version = tag->find("DataVersion"); version && upgrade::known(version->integer(), bundle.data_version))
        *tag = upgrade::raise(*tag, upgrade::Record::player);
    const auto* vehicle = tag->find("RootVehicle");
    auto body = protocol::nbt::Tag::compound();
    const auto* mark = tag->find("raid_omen_position");
    const bool perched = tag->find("ShoulderEntityLeft") || tag->find("ShoulderEntityRight");
    // SavedPearl cannot resume the recorded NoGravity and Tags. Keep
    // the player's inventory, progress and vehicle independently of it.
    const auto* pearls = lost ? tag->find("ender_pearls") : nullptr;
    const bool separate = vehicle || mark || perched || pearls;
    if (separate) {
        if (vehicle && !read_root) return std::unexpected("RootVehicle requires a world entity reader");
        for (std::size_t i = 0; i != tag->keys().size(); ++i)
            if (tag->keys()[i] != "RootVehicle" && tag->keys()[i] != "raid_omen_position" &&
                tag->keys()[i] != "ShoulderEntityLeft" && tag->keys()[i] != "ShoulderEntityRight" &&
                (!pearls || tag->keys()[i] != "ender_pearls"))
                body.set(tag->keys()[i], tag->items()[i]);
    }
    const auto local = embedded ? options.local_player : std::nullopt;
    auto player = read_body(separate ? body : *tag, bundle, local);
    std::vector<std::string> fields;
    if (!player && lost) {
        if (!separate) body = *tag;
        if (ordinary_attributes(body, fields)) player = read_body(body, bundle, local);
    }
    if (!player) return player;
    if (name(player->player) != id) return std::unexpected("UUID does not match file name");
    if (mark) {
        if (!raids || mark->type() != protocol::nbt::TagType::int_array || mark->array().size() != 3 ||
            !player->avatar || raids->marks.size() >= UINT16_MAX)
            return std::unexpected("invalid raid omen position");
        const auto& a = mark->array();
        const contracts::BlockPos pos{int(a[0]), int(a[1]), int(a[2])};
        if (!contracts::within_border(pos) || !bundle.shape(player->avatar->dimension).contains_y(pos.y))
            return std::unexpected("raid omen position outside level");
        if (player->avatar->dimension != contracts::DimensionId::the_nether &&
            gameplay::living::amplifier(player->avatar->living, 34))
            raids->marks.push_back({player->player, pos, player->avatar->dimension});
    }
    if (perched && !read_shoulders(*player, *tag, bundle, items))
        return std::unexpected("invalid or unsupported shoulder data");
    if (auto ok = read_inventory(*player, *tag, bundle, items); !ok) return std::unexpected(ok.error());
    const auto omitted = [&](const std::string& advancement, const std::string& why) {
        lost(place, "advancements of a player", (advancement.empty() ? "" : advancement + ": ") + why);
    };
    if (auto ok = read_progress(*player, tag->find("recipeBook"), progress, bundle, options, lost ? Omitted{omitted} : Omitted{}); !ok)
        return std::unexpected(ok.error());
    // Last: the vehicle claims identities in the world, and nothing after it
    // can refuse the player.
    if (vehicle) {
        if (auto ok = read_root(*player, *vehicle); !ok) {
            if (!lost) return std::unexpected(ok.error());
            lost(place, "vehicle of a player", ok.error());
            player->saved_boat.clear();
        }
    }
    if (pearls) lost(place, "player.ender_pearls", "saved projectiles omitted");
    for (const auto& field : fields) lost(place, "player " + field, {});
    return player;
}
} // namespace

std::vector<contracts::PlayerKey> identities(const fs::path& world) {
    std::vector<contracts::PlayerKey> keys;
    std::error_code ec;
    for (fs::directory_iterator it(world / "playerdata", ec), end; !ec && it != end; it.increment(ec)) {
        const auto stem = it->path().stem().string();
        contracts::PlayerKey key;
        std::size_t digits = 0;
        for (const char c : stem) {
            const auto digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (digit < 0 || digits == 32) continue;
            auto& half = digits++ < 16 ? key.hi : key.lo;
            half = half << 4 | static_cast<unsigned>(digit);
        }
        if (name(key) == stem) keys.push_back(key);
    }
    return keys;
}

std::expected<std::vector<Inventory>, std::string>
load(const fs::path& world, const contracts::VersionBundle& bundle, const PlayerFiles& options,
     const Items& items, Read read, const std::optional<protocol::nbt::Tag>& embedded,
     const ReadRoot& read_root, gameplay::RaidState* raids, const Lost& lost) try {
    auto data = names(world / "playerdata", ".dat", options.max_players, lost);
    if (!data) return std::unexpected(data.error());
    if (embedded && !options.local_player)
        return std::unexpected("level.dat Data.Player requires an explicit local player UUID");
    if (options.local_player) {
        if (*options.local_player == contracts::PlayerKey{}) return std::unexpected("empty local player UUID");
        if (!embedded) return std::unexpected("no Data.Player for the local player UUID");
        // Only this entry has an empty path. Reuse all named-progress,
        // budget, item and UUID checks without allowing shadowing.
        const auto [local, alone] = data->emplace(name(*options.local_player), fs::path{});
        if (data->size() > options.max_players) return std::unexpected("player file count limit exceeded");
        if (!alone) {
            // A single-player world keeps its host in both places and reads
            // level.dat.
            if (!lost) return std::unexpected("Data.Player conflicts with an independent playerdata file");
            lost("playerdata/" + local->second.filename().string(), {}, "level.dat holds the copy in use of the local player");
            local->second.clear();
        }
    }
    auto advances = names(world / "advancements", ".json", options.max_players, lost);
    if (!advances) return std::unexpected(advances.error());
    for (const auto& [id, path] : *advances)
        if (!data->contains(id)) {
            if (!lost) return std::unexpected("advancements without matching player " + path.string());
            lost("advancements/" + path.filename().string(), "advancements without a player", "no file in playerdata");
        }

    auto stats = names(world / "stats", ".json", options.max_players, lost);
    if (!stats) return std::unexpected(stats.error());
    for (const auto& [id, path] : *stats)
        if (!data->contains(id)) {
            if (!lost) return std::unexpected("statistics without matching player " + path.string());
            lost("stats/" + path.filename().string(), "statistics without a player", "no file in playerdata");
        }

    std::vector<Inventory> players;
    players.reserve(std::min<std::size_t>(data->size(), 256));
    ReadBudget budget{options.max_total_bytes};
    // One player from one of its two files. Spent bytes count in any case, and
    // too many of them end the import.
    const auto read_one = [&](const std::string& id, const fs::path& path,
                              std::optional<protocol::Bytes>& json) -> std::expected<Inventory, std::string> {
        const auto input = [&]() -> std::expected<protocol::Bytes, std::string> {
            if (!path.empty()) return read(path, options.max_file_bytes, true, budget);
            protocol::Writer encoded;
            protocol::nbt::write_named(encoded, "", *embedded);
            if (encoded.bytes().size() > std::min(options.max_file_bytes, budget.remaining)) {
                budget.over = true;
                return std::unexpected("player data exceeds byte limit");
            }
            budget.remaining -= encoded.bytes().size();
            return encoded.take();
        };
        auto bytes = input();
        if (!bytes) return std::unexpected((path.empty() ? "Data.Player" : path.string()) + ": " + bytes.error());
        // The text beside the player, absent when it cannot be read.
        const auto beside = [&](const Files& files, const char* what) -> std::expected<std::optional<protocol::Bytes>, std::string> {
            const auto it = files.find(id);
            if (it == files.end()) return std::nullopt;
            auto raw = read(it->second, options.max_file_bytes, false, budget);
            std::string why;
            if (!raw) why = it->second.string() + ": " + raw.error();
            else if (raw->empty()) why = std::format("empty {} {}", what, id);
            else return std::move(*raw);
            if (budget.over || !lost) return std::unexpected(why);
            lost("player " + id, std::string(what) + " of a player", why);
            return std::nullopt;
        };
        const auto text_of = [](const protocol::Bytes& raw) {
            return std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size());
        };
        // The backup shares the same advancement file. Read and charge it
        // once even when the first body fails validation after inflation.
        if (!json) {
            auto saved = beside(*advances, "advancements");
            if (!saved) return std::unexpected(saved.error());
            json = std::move(*saved).value_or(protocol::Bytes{});
        }
        std::optional<std::string_view> progress;
        if (!json->empty()) progress = text_of(*json);
        const auto marks = raids ? raids->marks.size() : 0;
        auto decoded = one(id, *bytes, progress, bundle, options, items, path.empty(), read_root, raids, lost);
        if (!decoded && raids) raids->marks.resize(marks);
        if (!decoded) return std::unexpected("player " + id + ": " + decoded.error());
        auto counts = beside(*stats, "statistics");
        if (!counts) return std::unexpected(counts.error());
        if (*counts) {
            std::vector<std::string> omitted;
            auto values = read_statistics(text_of(**counts), bundle, lost ? &omitted : nullptr);
            if (values) {
                decoded->statistics = std::move(*values);
                for (const auto& why : omitted) lost("player " + id, "statistics of a player", why);
            } else if (!lost) return std::unexpected("stats/" + id + ".json: " + values.error());
            else lost("player " + id, "statistics of a player", values.error());
        }
        return decoded;
    };
    for (const auto& [id, path] : *data) {
        const bool alone = path.extension() == ".dat_old";
        std::optional<protocol::Bytes> json;
        auto player = read_one(id, path, json);
        if (player && alone) {
            if (!lost) return std::unexpected("only the older file of player " + id);
            lost("player " + id, "newest save of a player", "no such file; the save before it was read");
        }
        if (!player && lost && !budget.over) {
            // The official servers turn to the copy of the save before.
            const auto why = player.error();
            auto old = path;
            old.replace_extension(".dat_old");
            if (!path.empty() && !alone && fs::is_regular_file(fs::symlink_status(old))) player = read_one(id, old, json);
            if (!player && budget.over) return std::unexpected(player.error());
            lost("player " + id, player ? "newest save of a player" : "player", player ? why + "; the save before it was read" : why);
            if (!player) continue;
        }
        if (!player) return std::unexpected(player.error());
        players.push_back(std::move(*player));
    }
    return players;
} catch (const std::exception& e) {
    return std::unexpected(std::string("reading player files: ") + e.what());
}

std::expected<void, std::string>
save(const fs::path& world, std::span<const Inventory> players, const contracts::VersionBundle& bundle,
     const PlayerFiles& options, const Items& items, Write write, std::optional<protocol::nbt::Tag>& embedded,
     const WriteRoot& write_root, const gameplay::RaidState* raids) try {
    if (players.size() > options.max_players) return std::unexpected("player file count limit exceeded");
    if (options.local_player && (*options.local_player == contracts::PlayerKey{} ||
        std::ranges::find(players, *options.local_player, &Inventory::player) == players.end()))
        return std::unexpected("no stored inventory for the local player UUID");
    if (players.empty()) return {};
    if (!fs::create_directory(world / "playerdata") || !fs::create_directory(world / "advancements") ||
        !fs::create_directory(world / "stats"))
        return std::unexpected("cannot reserve player directories");
    std::set<contracts::PlayerKey> seen;
    auto budget = options.max_total_bytes;
    for (const auto& player : players) {
        const auto id = name(player.player);
        const auto prefix = "player " + id + ": ";
        if (!seen.insert(player.player).second) return std::unexpected(prefix + "duplicate UUID");
        const bool local = options.local_player == player.player;
        auto root = write_body(player, bundle, local);
        if (!root) return std::unexpected(prefix + root.error());
        if (raids && player.avatar && gameplay::living::amplifier(player.avatar->living, 34)) {
            const auto it = std::ranges::find(raids->marks, player.player, &gameplay::RaidMark::player);
            if (it != raids->marks.end() && it->dimension == player.avatar->dimension) {
                const auto [x,y,z] = it->origin;
                root->set("raid_omen_position", protocol::nbt::Tag::int_array({x,y,z}));
            }
        }
        if (!player.saved_boat.empty() || (player.avatar && player.avatar->vehicle.value)) {
            if (!write_root) return std::unexpected(prefix + "RootVehicle requires a world entity writer");
            auto vehicle = write_root(player);
            if (!vehicle) return std::unexpected(prefix + vehicle.error());
            if (*vehicle) root->set("RootVehicle", std::move(**vehicle));
        }
        if (!write_shoulders(player, *root, bundle, items))
            return std::unexpected(prefix + "cannot project shoulder data");
        if (auto ok = write_inventory(player, *root, bundle, items); !ok) return std::unexpected(prefix + ok.error());
        auto progress = write_progress(player, bundle, options);
        if (!progress) return std::unexpected(prefix + progress.error());
        root->set("recipeBook", std::move(progress->recipes));
        if (nested::nesting(*root) > max_nbt_depth) return std::unexpected(prefix + "player data is nested too deep");
        protocol::Writer encoded;
        protocol::nbt::write_named(encoded, "", *root);
        const auto& data = encoded.bytes();
        const auto json = std::as_bytes(std::span{progress->advancements});
        if (data.size() > options.max_file_bytes || data.size() > budget || json.size() > budget - data.size())
            return std::unexpected(prefix + "player files exceed byte limit");
        budget -= data.size() + json.size();
        auto stats = write_statistics(player.statistics, bundle);
        if (!stats) return std::unexpected(prefix + stats.error());
        if (stats->size() > options.max_file_bytes || stats->size() > budget)
            return std::unexpected(prefix + "statistics exceed byte limit");
        budget -= stats->size();
        if (auto ok = write(world / "stats" / (id + ".json"), std::as_bytes(std::span{*stats}),
                            options.max_file_bytes, false); !ok) return ok;
        if (local) embedded = std::move(*root);
        else if (auto ok = write(world / "playerdata" / (id + ".dat"), data, options.max_file_bytes, true); !ok) return ok;
        if (auto ok = write(world / "advancements" / (id + ".json"), json, options.max_file_bytes, false); !ok) return ok;
    }
    return {};
} catch (const std::exception& e) {
    return std::unexpected(std::string("writing player files: ") + e.what());
}

} // namespace circuit::server::anvil::players
