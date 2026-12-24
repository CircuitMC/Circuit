// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_players.hpp"
#include "anvil_nested.hpp"
#include "anvil_seats.hpp"
#include "anvil_knowledge.hpp"
#include "anvil_statistics.hpp"
#include "anvil_player_body.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <algorithm>
#include <exception>
#include <format>
#include <map>
#include <set>

namespace circuit::server::anvil::players {
namespace {
namespace fs = std::filesystem;
using Inventory = gameplay::PlayerInventory;
using Files = std::map<std::string, fs::path>;

std::expected<Files, std::string> names(const fs::path& directory, std::string_view expected, std::size_t max) {
    Files paths;
    const auto status = fs::symlink_status(directory);
    if (!fs::exists(status)) return paths;
    if (!fs::is_directory(status)) return std::unexpected("expected real directory " + directory.string());
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto& path = entry.path();
        if (!fs::is_regular_file(entry.symlink_status()))
            return std::unexpected("unexpected link or non-file " + path.string());
        if (expected == ".dat" && path.extension() == ".dat_old") continue;
        if (path.extension() != expected || path.stem().string().size() != 36)
            return std::unexpected("unrecognized player file " + path.string());
        if (paths.size() >= max) return std::unexpected("player file count limit exceeded");
        if (!paths.emplace(path.stem().string(), path).second)
            return std::unexpected("duplicate player file " + path.string());
    }
    return paths;
}

std::string name(contracts::PlayerKey player) {
    return contracts::uuid_text(player.hi, player.lo);
}

std::expected<Inventory, std::string> one(std::string_view id, std::span<const std::byte> bytes,
                                         std::optional<std::string_view> progress, const contracts::VersionBundle& bundle,
                                         const PlayerFiles& options, const Items& items, bool embedded, const ReadRoot& read_root, gameplay::RaidState* raids) {
    protocol::Reader reader(bytes);
    std::string root_name;
    auto tag = protocol::nbt::read_named(reader, root_name,
        {.max_depth = max_nbt_depth, .max_bytes = bytes.size(), .reject_duplicate_keys = true});
    if (!tag || reader.remaining() || !root_name.empty()) return std::unexpected("invalid player NBT or trailing data");
    const auto* vehicle = tag->find("RootVehicle");
    auto body = protocol::nbt::Tag::compound();
    const auto* mark = tag->find("raid_omen_position");
    const bool perched = tag->find("ShoulderEntityLeft") || tag->find("ShoulderEntityRight");
    if (vehicle || mark || perched) {
        if (vehicle && !read_root) return std::unexpected("RootVehicle requires a world entity reader");
        for (std::size_t i = 0; i != tag->keys().size(); ++i)
            if (tag->keys()[i] != "RootVehicle" && tag->keys()[i] != "raid_omen_position" &&
                tag->keys()[i] != "ShoulderEntityLeft" && tag->keys()[i] != "ShoulderEntityRight")
                body.set(tag->keys()[i], tag->items()[i]);
    }
    auto player = read_body(vehicle || mark || perched ? body : *tag, bundle, embedded ? options.local_player : std::nullopt);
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
    if (vehicle) {
        if (auto ok = read_root(*player, *vehicle); !ok) return std::unexpected(ok.error());
    }
    if (perched && !read_shoulders(*player, *tag, bundle, items))
        return std::unexpected("invalid or unsupported shoulder data");
    if (auto ok = read_inventory(*player, *tag, bundle, items); !ok) return std::unexpected(ok.error());
    if (auto ok = read_progress(*player, tag->find("recipeBook"), progress, bundle, options); !ok)
        return std::unexpected(ok.error());
    return player;
}
} // namespace

std::expected<std::vector<Inventory>, std::string>
load(const fs::path& world, const contracts::VersionBundle& bundle, const PlayerFiles& options,
     const Items& items, Read read, const std::optional<protocol::nbt::Tag>& embedded,
     const ReadRoot& read_root, gameplay::RaidState* raids) try {
    auto data = names(world / "playerdata", ".dat", options.max_players);
    if (!data) return std::unexpected(data.error());
    if (embedded && !options.local_player)
        return std::unexpected("level.dat Data.Player requires an explicit local player UUID");
    if (options.local_player) {
        if (*options.local_player == contracts::PlayerKey{}) return std::unexpected("empty local player UUID");
        if (!embedded) return std::unexpected("no Data.Player for the local player UUID");
        if (data->size() >= options.max_players) return std::unexpected("player file count limit exceeded");
        // Only this entry has an empty path. Reuse all named-progress,
        // budget, item and UUID checks without allowing shadowing.
        if (!data->emplace(name(*options.local_player), fs::path{}).second)
            return std::unexpected("Data.Player conflicts with an independent playerdata file");
    }
    auto advances = names(world / "advancements", ".json", options.max_players);
    if (!advances) return std::unexpected(advances.error());
    for (const auto& [id, path] : *advances)
        if (!data->contains(id)) return std::unexpected("advancements without matching player " + path.string());

    auto stats = names(world / "stats", ".json", options.max_players);
    if (!stats) return std::unexpected(stats.error());
    for (const auto& [id, path] : *stats)
        if (!data->contains(id)) return std::unexpected("statistics without matching player " + path.string());

    std::vector<Inventory> players;
    players.reserve(std::min<std::size_t>(data->size(), 256));
    auto budget = options.max_total_bytes;
    for (const auto& [id, path] : *data) {
        const auto limit = std::min(options.max_file_bytes, budget);
        const auto input = [&]() -> std::expected<protocol::Bytes, std::string> {
            if (!path.empty()) return read(path, limit, true);
            protocol::Writer encoded;
            protocol::nbt::write_named(encoded, "", *embedded);
            return encoded.bytes();
        };
        auto bytes = input();
        if (!bytes) return std::unexpected(path.string() + ": " + bytes.error());
        if (bytes->size() > limit) return std::unexpected("player data exceeds byte limit");
        budget -= bytes->size();
        protocol::Bytes json;
        std::optional<std::string_view> progress;
        if (const auto it = advances->find(id); it != advances->end()) {
            const auto max = std::min(options.max_file_bytes, budget);
            auto raw = read(it->second, max, false);
            if (!raw) return std::unexpected(it->second.string() + ": " + raw.error());
            if (raw->empty() || raw->size() > max) return std::unexpected("empty or oversized player advancement file " + id);
            budget -= raw->size();
            json = std::move(*raw);
            progress.emplace(reinterpret_cast<const char*>(json.data()), json.size());
        }
        auto decoded = one(id, *bytes, progress, bundle, options, items, path.empty(), read_root, raids);
        if (!decoded) return std::unexpected("player " + id + ": " + decoded.error());
        if (const auto it = stats->find(id); it != stats->end()) {
            const auto max = std::min(options.max_file_bytes, budget);
            auto raw = read(it->second, max, false);
            if (!raw) return std::unexpected(it->second.string() + ": " + raw.error());
            if (raw->empty() || raw->size() > max) return std::unexpected("empty or oversized statistics " + id);
            budget -= raw->size();
            auto values = read_statistics({reinterpret_cast<const char*>(raw->data()), raw->size()}, bundle);
            if (!values) return std::unexpected(it->second.string() + ": " + values.error());
            decoded->statistics = std::move(*values);
        }
        players.push_back(std::move(*decoded));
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
