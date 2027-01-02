// SPDX-License-Identifier: AGPL-3.0-only
#include "server_properties.hpp"
#include "../src/server/density_preset.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/auth/crypto.hpp>
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace circuit::app {
namespace {
namespace fs = std::filesystem;

// Read for the file's sake only. Another value than the default changes
// nothing in this server, and the operator is told so.
constexpr std::string_view ineffective[]{
    "enable-jmx-monitoring", "enable-rcon", "function-permission-level", "initial-disabled-packs",
    "max-tick-time", "prevent-proxy-connections", "rcon.password", "rcon.port",
    "region-file-compression", "text-filtering-config",
};

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::invalid_argument("cannot open " + path.string());
    std::string text;
    char block[4096];
    while (input.read(block, sizeof(block)) || input.gcount()) {
        text.append(block, static_cast<std::size_t>(input.gcount()));
        if (text.size() > server::Properties::max_bytes) break;
    }
    if (input.bad()) throw std::invalid_argument("cannot read " + path.string());
    return text;
}

// The world stays in the server directory. An official server also accepts a
// path that leaves it. Here that takes --world, which names a path openly.
fs::path level(const fs::path& directory, const std::string& name) {
    const fs::path relative(name);
    if (name.empty() || name.contains('\0') || relative.is_absolute() ||
        std::ranges::any_of(relative, [](const auto& part) { return part == ".."; }) ||
        relative.lexically_normal() == ".")
        throw std::invalid_argument("level-name must name a directory inside the server directory. Use --world for another place");
    return directory / relative.lexically_normal();
}

// The names in initial-enabled-packs, in their order.
std::vector<std::string> pack_names(std::string_view list) {
    std::vector<std::string> names;
    for (const auto part : std::views::split(list, ',')) {
        std::string_view name(part.begin(), part.end());
        const auto first = name.find_first_not_of(' ');
        if (first == std::string_view::npos) continue;
        name = name.substr(first, name.find_last_not_of(' ') - first + 1);
        if (!std::ranges::contains(names, name)) names.emplace_back(name);
    }
    return names;
}

std::uint16_t port(const server::Properties& values, std::string_view key) {
    const auto number = values.number(key);
    if (number < 0 || number > 65535) throw std::invalid_argument(std::format("{} is out of range: {}", key, number));
    return static_cast<std::uint16_t>(number);
}

storage::Status failure(std::string_view what, const fs::path& path) {
    return std::unexpected(std::format("{} {}: {}", what, path.string(), std::strerror(errno)));
}
} // namespace

PropertiesFile::PropertiesFile(fs::path path) : path_(std::move(path)) {
    // Write through a link instead of replacing it.
    if (fs::exists(path_)) {
        path_ = fs::canonical(path_);
        if (!fs::is_regular_file(path_)) throw std::invalid_argument("not a regular file: " + path_.string());
        values_ = server::Properties::parse(read(path_));
        existed_ = true;
    } else {
        path_ = fs::absolute(path_);
        if (!fs::is_directory(path_.parent_path()))
            throw std::invalid_argument("no directory for " + path_.string());
    }
}

Config PropertiesFile::config() {
    notes_ = values_.warnings();
    const auto& v = values_;
    const auto small = [&](std::string_view key, std::int32_t low, std::int32_t high) {
        const auto wanted = v.number(key);
        const auto used = std::clamp<std::int64_t>(wanted, low, high);
        if (used != wanted) notes_.push_back(std::format("{}={} is outside the supported range, using {}", key, wanted, used));
        return static_cast<std::int32_t>(used);
    };
    Config c;
    c.server_directory = path_.parent_path();
    c.world = level(c.server_directory, v.text("level-name"));
    c.address = v.text("server-ip");
    if (c.address.empty()) c.address = "0.0.0.0";
    else if (c.address == "localhost") c.address = "127.0.0.1";
    c.port = port(v, "server-port");
    c.enable_query = v.flag("enable-query");
    c.query_port = port(v, "query.port");
    if (c.enable_query && !c.query_port) throw std::invalid_argument("query.port is out of range: 0");
    c.motd = v.text("motd");
    c.offline = !v.flag("online-mode");
    c.status = v.flag("enable-status");
    c.hide_online_players = v.flag("hide-online-players");
    c.accepts_transfers = v.flag("accepts-transfers");
    c.enforce_secure_profile = v.flag("enforce-secure-profile");
    c.allow_flight = v.flag("allow-flight");
    c.command_blocks = v.flag("enable-command-block");
    c.force_game_mode = v.flag("force-gamemode");
    c.host_rules = {.hardcore = v.flag("hardcore"), .pvp = v.flag("pvp"), .nether = v.flag("allow-nether"),
                    .size = static_cast<std::int32_t>(v.number("max-world-size")),
                    .chain = static_cast<std::int32_t>(v.number("max-chained-neighbor-updates"))};
    if (const auto used = gameplay::limited_updates(c.host_rules); used != c.host_rules) {
        notes_.push_back(std::format("max-chained-neighbor-updates={} is outside the supported range, using {}",
                                     c.host_rules.chain, used.chain));
        c.host_rules = used;
    }
    c.enforce_whitelist = v.flag("enforce-whitelist");
    c.whitelist = v.flag("white-list");
    c.idle_minutes = small("player-idle-timeout", 0, INT32_MAX);
    c.op_level = static_cast<std::uint8_t>(small("op-permission-level", 0, 4));
    // Nobody can join a server for zero players or fewer.
    c.players = static_cast<std::int32_t>(std::max<std::int64_t>(v.number("max-players"), 0));
    c.connections = std::clamp<std::size_t>(static_cast<std::size_t>(c.players) * 2, c.connections, 100000);
    c.view = static_cast<std::uint8_t>(small("view-distance", 2, 32));
    c.simulation = static_cast<std::uint8_t>(small("simulation-distance", 1, 8));
    c.compression = static_cast<std::int32_t>(std::clamp<std::int64_t>(v.number("network-compression-threshold"), -1, 1 << 20));
    c.pause_seconds = static_cast<std::int32_t>(v.number("pause-when-empty-seconds"));
    c.rate_limit = static_cast<std::int32_t>(std::max<std::int64_t>(v.number("rate-limit"), 0));
    c.spawn_protection = static_cast<std::int32_t>(std::max<std::int64_t>(v.number("spawn-protection"), 0));
    c.broadcast_range = static_cast<std::int32_t>(v.number("entity-broadcast-range-percentage"));
    c.set("difficulty", v.text("difficulty"));
    c.set("game-mode", v.text("gamemode"));

    if (const auto& link = v.text("bug-report-link"); !link.empty()) {
        try {
            c.set("bug-report-link", link);
        } catch (const std::exception&) {
            notes_.push_back("Failed to parse bug link " + link);
        }
    }
    // Each unusable part of the offer is left out. The rest still counts.
    if (const auto& url = v.text("resource-pack"); !url.empty()) {
        const auto usable = [&](auto field, const std::string& value) {
            Config::ClientPack trial;
            trial.url = "x";
            trial.*field = value;
            try {
                return trial.resolve(c.protocol()).has_value();
            } catch (const std::invalid_argument&) {
                return false;
            }
        };
        using Pack = Config::ClientPack;
        c.client_pack.url = url;
        c.client_pack.required = v.flag("require-resource-pack");
        if (const auto& sha1 = v.text("resource-pack-sha1"); usable(&Pack::sha1, sha1)) c.client_pack.sha1 = sha1;
        else notes_.push_back("Invalid sha1 for resource-pack-sha1");
        if (const auto& id = v.text("resource-pack-id"); usable(&Pack::id, id)) c.client_pack.id = id;
        else notes_.push_back(std::format("Failed to parse '{}' into UUID", id));
        if (const auto& prompt = v.text("resource-pack-prompt"); usable(&Pack::prompt, prompt)) c.client_pack.prompt = prompt;
        else notes_.push_back(std::format("Failed to parse resource pack prompt '{}'", prompt));
    }
    for (const auto& name : pack_names(v.text("initial-enabled-packs")))
        if (name != "vanilla" && !std::ranges::contains(data::experiment_names, name))
            notes_.push_back(std::format("initial-enabled-packs: no built-in pack {}. Use data-pack in --config for your own packs", name));
    for (const auto key : ineffective)
        if (!v.is_default(key)) notes_.push_back(std::format("{} has no effect yet", key));
    c.inherited = {"white-list", "player-idle-timeout", "resource-pack", "resource-pack-id", "resource-pack-sha1",
                   "resource-pack-prompt", "require-resource-pack"};
    return c;
}

void PropertiesFile::create_world(Config& c) {
    // A saved world keeps the seed and generator it was made with.
    if (c.world.empty() || fs::exists(c.world / "manifest")) return;
    if (c.seed_source == Config::SeedSource::implicit) {
        // The setter takes the escapes of a properties file.
        std::string seed;
        for (const char ch : values_.text("level-seed")) {
            if (ch == '\\') seed += ch;
            seed += ch;
        }
        c.set("level-seed", seed);
    }
    if (c.builtin_pack.empty())
        for (const auto& name : pack_names(values_.text("initial-enabled-packs")))
            if (std::ranges::contains(data::experiment_names, name)) c.set("builtin-pack", name);
    if (!c.flat_type && c.density_preset.empty() && !c.explicit_floor && !c.void_preset && c.flat_layers.empty())
        select_generator(c);
    // Choosing the terrain in --config leaves the other properties in force.
    // A flat world can generate structures only with explicit structure sets.
    if (!c.use_v15) return;
    if (!c.spawn_monsters) c.spawn_monsters = values_.flag("spawn-monsters");
    // Survival decides its structure default after the --bonus-chest option.
    if (c.survival_defaults && !values_.specified("generate-structures")) return;
    if (!c.generate_structures && (!c.density_preset.empty() || !c.structure_sets.empty()))
        c.generate_structures = values_.flag("generate-structures");
}

void PropertiesFile::select_generator(Config& c) {
    auto type = values_.text("level-type");
    if (!type.contains(':')) type = "minecraft:" + type;
    if (type == "minecraft:flat") {
        const auto& settings = values_.text("generator-settings");
        const auto json = auth::Json::parse(settings, 8);
        if (!json || json->kind() != auth::Json::Kind::object) throw std::invalid_argument("generator-settings is not a JSON object");
        c.set("level-type", type);
        c.set("generator-settings", json->find("layers") ? settings :
            R"({"biome":"minecraft:plains","layers":[{"block":"minecraft:bedrock","height":1},)"
            R"({"block":"minecraft:dirt","height":2},{"block":"minecraft:grass_block","height":1}],)"
            R"("features":false,"lakes":false,"structure_overrides":[]})");
        return;
    }
    if (type == "minecraft:single_biome_surface") throw std::invalid_argument("level-type=single_biome_surface is not supported");
    if (!server::builtin_world_preset(type)) {
        notes_.push_back(std::format("Failed to parse level-type {}, defaulting to minecraft:normal", values_.text("level-type")));
        type = "minecraft:normal";
    }
    // The survival preset reports each missing data source by name at
    // final validation, after all creation settings have been selected.
    if (!c.survival_defaults && !c.preset_source(type))
        throw std::invalid_argument(std::format(
            "a new world with level-type={} needs player-rules=v15, vanilla-server-jar and biome-reports", type));
    c.set("level-type", type);
}

storage::Status PropertiesFile::save() const {
    const auto text = values_.write(std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    if (text.size() > server::Properties::max_bytes)
        return std::unexpected("writing server.properties would exceed 1 MiB");
    // The file can hold a password. Never make it readable to more users
    // than before, not even for a moment.
    struct stat old {};
    const bool present = ::stat(path_.c_str(), &old) == 0;
    auto stage = path_;
    stage += ".pending-";
    for (const auto byte : auth::random_bytes(8)) stage += std::format("{:02x}", std::to_integer<unsigned>(byte));
    const int fd = ::open(stage.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return failure("cannot create", stage);
    bool done = true;
    for (std::string_view rest(text); done && !rest.empty();) {
        const auto count = ::write(fd, rest.data(), rest.size());
        if (count > 0) rest.remove_prefix(static_cast<std::size_t>(count));
        else if (errno != EINTR) done = false;
    }
    done = done && (!present || ::fchmod(fd, old.st_mode & 0777) == 0) && ::fsync(fd) == 0;
    auto status = done ? storage::Status{} : failure("cannot write", stage);
    if (::close(fd) != 0 && status) status = failure("cannot close", stage);
    if (status && ::rename(stage.c_str(), path_.c_str()) != 0) status = failure("cannot replace", path_);
    if (!status) {
        ::unlink(stage.c_str());
        return status;
    }
    return storage::PosixFilesystem{}.sync_directory(path_.parent_path());
}

storage::Status PropertiesFile::save(bool whitelist, std::int32_t idle_minutes) {
    auto previous = values_;
    values_.set("white-list", whitelist ? "true" : "false");
    values_.set("player-idle-timeout", std::to_string(idle_minutes));
    auto status = save();
    if (!status) values_ = std::move(previous);
    return status;
}

} // namespace circuit::app
