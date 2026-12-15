// SPDX-License-Identifier: AGPL-3.0-only
#include "config.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace circuit::app {
namespace {
template<class T> T number(std::string_view text, T low, T high) {
    T n{};
    const auto end = text.data() + text.size();
    const auto [p, error] = std::from_chars(text.data(), end, n);
    if (error != std::errc{} || p != end || n < low || n > high)
        throw std::invalid_argument("number outside supported range");
    return n;
}

entity::Uuid world_namespace(const std::string& text) {
    std::string compact(text);
    std::erase(compact, '-');
    if (compact.size() != 32) throw std::invalid_argument("expected a canonical entity namespace UUID");
    protocol::Uuid uuid{};
    const auto* start = compact.data();
    const auto a = std::from_chars(start, start + 16, uuid.high, 16);
    const auto b = std::from_chars(start + 16, start + 32, uuid.low, 16);
    if (a.ec != std::errc{} || b.ec != std::errc{} || uuid == protocol::Uuid{} || text != uuid.text())
        throw std::invalid_argument("expected a nonzero lower-case entity namespace UUID");
    return {uuid.high, uuid.low};
}

std::uint8_t choice(const std::string& value, std::initializer_list<std::string_view> options) {
    std::uint8_t index = 0;
    for (auto name : options) {
        if (value == name) return index;
        ++index;
    }
    throw std::invalid_argument("unknown value " + value);
}
} // namespace

void Config::set(std::string_view key, const std::string& value) {
    if (value.empty() && key != "motd") throw std::invalid_argument("missing value for " + std::string(key));
    if (key == "bind-address") address = value;
    else if (key == "port") port = number<std::uint16_t>(value, 0, 65535);
    else if (key == "allow-local-commands") allow_local_commands = choice(value, {"false", "true"}) == 1;
    else if (key == "player-rules") player_rules = choice(value, {"false", "true"}) == 1;
    else if (key == "entity-namespace") entity_namespace = world_namespace(value);
    else if (key == "game-version") version = value;
    else if (key == "motd") motd = value;
    else if (key == "online-mode") offline = choice(value, {"true", "false"}) == 1;
    else if (key == "game-mode") game_mode = choice(value, {"survival", "creative"});
    else if (key == "difficulty") difficulty = choice(value, {"peaceful", "easy", "normal", "hard"});
    else if (key == "max-players") players = number(value, 1, 10000);
    else if (key == "max-connections") connections = number<std::size_t>(value, 1, 100000);
    else if (key == "max-queued-bytes") queued_bytes = number<std::size_t>(value, 65536, 1 << 30);
    else if (key == "view-distance") view = number<std::uint8_t>(value, 2, 32);
    else if (key == "simulation-distance") simulation = number<std::uint8_t>(value, 1, 8);
    else if (key == "compression-threshold") compression = number(value, -1, 1 << 20);
    else if (key == "pause-when-empty-seconds") pause_seconds = number(value, INT32_MIN, INT32_MAX);
    else if (key == "login-timeout") login_timeout = number(value, 1, 600);
    else if (key == "keep-alive-timeout") keep_alive_timeout = number(value, 1, 600);
    else if (key == "world-directory") world = value;
    else if (key == "autosave-ticks") autosave = number(value, 20, 1728000);
    else if (key == "log-sync-ticks") sync = number(value, 1, 1200);
    else if (key == "vanilla-server-jar") packs.vanilla_jar = value;
    else if (key == "data-pack") packs.packs.emplace_back(value);
    else if (key == "floor-y") floor_y = number(value, -2048, 2047);
    else if (key == "seed") seed = number<std::uint64_t>(value, 0, INT64_MAX);
    else if (key.starts_with("game-rule.") && key.size() > 10)
        rules[std::string(key.substr(10))] = value == "true" ? 1 : value == "false" ? 0 : number(value, INT32_MIN, INT32_MAX);
    else throw std::invalid_argument("unknown config key " + std::string(key));
}

const contracts::VersionBundle& Config::bundle() const {
    if (allow_local_commands && (!offline || (address != "127.0.0.1" && address != "::1")))
        throw std::invalid_argument("allow-local-commands requires offline login and a loopback address");
    if (player_rules && !entity_namespace) throw std::invalid_argument("--player-rules requires --entity-namespace");
    const auto rules_id = player_rules ? contracts::player_rules : contracts::identity_rules;
    const auto selected = entity_namespace ? contracts::BundleRegistry::select_for_replay(version, rules_id)
                                           : contracts::BundleRegistry::select_for_simulation(version);
    if (!selected) throw std::invalid_argument("no executable rules for " + version);
    const auto& b = **selected;
    if (!b.world.contains_y(floor_y) || !b.world.contains_y(floor_y + 2))
        throw std::invalid_argument("floor-y must leave room for spawn");
    for (const auto& [name, value] : rules)
        if (!gameplay::check_game_rule(b, {name, value}))
            throw std::invalid_argument("invalid game-rule." + name);
    return b;
}

Config parse_config(std::string_view text) {
    Config config;
    std::istringstream input{std::string(text)};
    std::string line;
    unsigned n = 0;
    while (std::getline(input, line)) {
        ++n;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        const auto eq = line.find('=', first);
        try {
            if (eq == std::string::npos) throw std::invalid_argument("expected key=value");
            config.set(line.substr(first, eq - first), line.substr(eq + 1));
        } catch (const std::invalid_argument& error) {
            throw std::invalid_argument("line " + std::to_string(n) + ": " + error.what());
        }
    }
    return config;
}

Config load_config(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::invalid_argument("cannot open config " + path.string());
    return parse_config(std::string(std::istreambuf_iterator<char>(input), {}));
}
} // namespace circuit::app
