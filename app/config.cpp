// SPDX-License-Identifier: AGPL-3.0-only
#include "config.hpp"
#include "../src/server/registries.hpp"
#include <circuit/auth/json.hpp>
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

using auth::Json;

const Json& field(const Json& object, std::string_view name, Json::Kind type) {
    const auto* value = object.find(name);
    if (!value || value->kind() != type)
        throw std::invalid_argument("generator-settings: missing or invalid " + std::string(name));
    return *value;
}

struct FlatSettings {
    gameplay::FlatLayers layers;
    std::string biome;
    std::optional<gameplay::VoidPreset> void_preset{};
};

FlatSettings parse_flat_settings(std::string_view text) {
    if (text.size() > 128 * 1024) throw std::invalid_argument("generator-settings exceeds 128 KiB");
    const auto json = Json::parse(text, 3);
    if (!json) throw std::invalid_argument("generator-settings: " + json.error());

    // Json stores numbers as doubles. Check integer spelling before a rounded
    // fraction can be mistaken for a whole block. Ignore escaped string data.
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (quoted && text[i] == '\\') ++i;
        else if (text[i] == '"') quoted = !quoted;
        else if (!quoted && text[i] >= '0' && text[i] <= '9' && i + 1 < text.size() &&
                 (text[i + 1] == '.' || text[i + 1] == 'e' || text[i + 1] == 'E'))
            throw std::invalid_argument("flat layer heights require integer literals");
    }

    // Empty terrain is explicit. An ordinary choice of the same biome can
    // still have layers, and omission of the settings selects the legacy floor.
    const auto& biome = field(*json, "biome", Json::Kind::string).as_string();
    const auto& layers = field(*json, "layers", Json::Kind::array).items();
    const bool structures = json->find("structure_overrides") != nullptr;
    if (json->members().size() != (structures ? 5u : 4u))
        throw std::invalid_argument("unexpected or duplicate flat generator setting");
    if (field(*json, "lakes", Json::Kind::boolean).as_bool() || field(*json, "features", Json::Kind::boolean).as_bool() ||
        (structures && !field(*json, "structure_overrides", Json::Kind::array).items().empty()))
        throw std::invalid_argument("flat generation does not support lakes, features or structures");
    if (layers.empty()) {
        if (biome != "minecraft:the_void") throw std::invalid_argument("empty layers require minecraft:the_void");
        return {{}, biome, gameplay::VoidPreset{structures}};
    }
    if (!structures) throw std::invalid_argument("positive flat layers require empty structure_overrides");
    gameplay::FlatLayers result;
    result.reserve(layers.size());
    for (const auto& layer : layers) {
        if (layer.members().size() != 2) throw std::invalid_argument("a flat layer needs exactly block and height");
        const auto& block = field(layer, "block", Json::Kind::string).as_string();
        const auto height = field(layer, "height", Json::Kind::number).as_number();
        if (height < 1 || height > INT32_MAX) throw std::invalid_argument("flat layer height outside supported range");
        result.push_back({block, static_cast<std::int32_t>(height)});
    }
    return {std::move(result), biome};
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

bool known_flat_biome(const contracts::VersionBundle& bundle, std::string_view name) {
    const auto* registries = server::synced_registries(bundle.schema.registries);
    return registries && server::registry_index(*registries, "minecraft:worldgen/biome", name).has_value();
}

std::optional<net::ResourcePackOffer> Config::ClientPack::resolve() const {
    const auto given = [](const auto& property) { return property && !property->empty(); };
    if (!given(url)) {
        if (given(id) || given(sha1) || given(prompt) || required.value_or(false))
            throw std::invalid_argument("resource-pack is required when configuring a client pack");
        return {};
    }
    // The client resolves the location. Preserve the exact bytes supplied by
    // the operator, including any query, when computing the pack identity.
    if (std::ranges::any_of(*url, [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
        throw std::invalid_argument("control character in resource-pack");
    std::optional<std::string> message;
    if (given(prompt)) {
        const auto component = Json::parse(*prompt, 2);
        if (!component) throw std::invalid_argument("expected a JSON text component in resource-pack-prompt");
        if (component->kind() == Json::Kind::string) message = component->as_string();
        else if (component->kind() == Json::Kind::object && component->members().size() == 1) {
            const auto* text = component->find("text");
            if (text && text->kind() == Json::Kind::string) message = text->as_string();
        }
        if (!message) throw std::invalid_argument("resource-pack-prompt supports literal text only");
    }
    return net::make_resource_pack_offer(*url, id.value_or(""), sha1.value_or(""), required.value_or(false),
                                         std::move(message));
}

void Config::set(std::string_view key, const std::string& value) {
    const auto once = [&](auto& field, auto parsed) {
        if (field) throw std::invalid_argument("duplicate " + std::string(key));
        field = std::move(parsed);
    };
    if (key == "resource-pack") return once(client_pack.url, value);
    if (key == "resource-pack-id") return once(client_pack.id, value);
    if (key == "resource-pack-sha1") return once(client_pack.sha1, value);
    if (key == "resource-pack-prompt") return once(client_pack.prompt, value);
    if (key == "require-resource-pack") return once(client_pack.required, choice(value, {"false", "true"}) == 1);
    if (value.empty() && key != "motd") throw std::invalid_argument("missing value for " + std::string(key));
    if (key == "bind-address") address = value;
    else if (key == "port") port = number<std::uint16_t>(value, 0, 65535);
    else if (key == "allow-local-commands") allow_local_commands = choice(value, {"false", "true"}) == 1;
    else if (key == "allow-flight") allow_flight = choice(value, {"false", "true"}) == 1;
    else if (key == "player-rules") player_rules = choice(value, {"false", "true"}) == 1;
    else if (key == "entity-namespace") entity_namespace = world_namespace(value);
    else if (key == "game-version") version = value;
    else if (key == "motd") motd = value;
    else if (key == "hide-online-players") hide_online_players = choice(value, {"false", "true"}) == 1;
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
    else if (key == "builtin-pack") {
        if (!builtin_pack.empty()) throw std::invalid_argument("choose one built-in pack");
        builtin_pack = value;
    } else if (key == "data-pack") packs.packs.emplace_back(value);
    else if (key == "floor-y") {
        floor_y = number(value, -2048, 2047);
        explicit_floor = true;
    } else if (key == "level-type") {
        if (flat_type || value != "minecraft:flat")
            throw std::invalid_argument("expected a single level-type=minecraft:flat");
        flat_type = true;
    } else if (key == "generator-settings") {
        if (void_preset || !flat_layers.empty()) throw std::invalid_argument("duplicate generator-settings");
        auto settings = parse_flat_settings(value);
        flat_layers = std::move(settings.layers);
        flat_biome = std::move(settings.biome);
        void_preset = settings.void_preset;
    } else if (key == "seed") seed = static_cast<std::uint64_t>(number<std::int64_t>(value, INT64_MIN, INT64_MAX));
    else if (key.starts_with("game-rule.") && key.size() > 10)
        rules[std::string(key.substr(10))] = value == "true" ? 1 : value == "false" ? 0 : number(value, INT32_MIN, INT32_MAX);
    else throw std::invalid_argument("unknown config key " + std::string(key));
}

const contracts::VersionBundle& Config::bundle() const {
    (void)client_pack.resolve();
    if (allow_local_commands && (!offline || (address != "127.0.0.1" && address != "::1")))
        throw std::invalid_argument("allow-local-commands requires offline login and a loopback address");
    if (player_rules && !entity_namespace) throw std::invalid_argument("--player-rules requires --entity-namespace");
    const auto rules_id = player_rules ? contracts::player_rules : contracts::identity_rules;
    const auto selected = entity_namespace ? contracts::BundleRegistry::select_for_replay(version, rules_id)
                                           : contracts::BundleRegistry::select_for_simulation(version);
    if (!selected) throw std::invalid_argument("no executable rules for " + version);
    const auto& b = **selected;
    if (flat_type != (void_preset || !flat_layers.empty()))
        throw std::invalid_argument("level-type=minecraft:flat and generator-settings must be specified together");
    if (!flat_type && flat_biome != "minecraft:plains")
        throw std::invalid_argument("a non-default biome requires explicit generator settings");
    if (flat_type) {
        if (void_preset && (!flat_layers.empty() || flat_biome != "minecraft:the_void"))
            throw std::invalid_argument("invalid empty generator");
        if (!known_flat_biome(b, flat_biome)) throw std::invalid_argument("unknown flat biome for " + version);
        if (explicit_floor) throw std::invalid_argument("flat layers cannot be combined with floor-y");
        if (!void_preset) {
            if (auto column = gameplay::expand_flat_layers(b, flat_layers); !column)
                throw std::invalid_argument(column.error());
        }
    } else if (!b.world.contains_y(floor_y) || !b.world.contains_y(floor_y + 2))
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
