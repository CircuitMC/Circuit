// SPDX-License-Identifier: AGPL-3.0-only
#include "config.hpp"
#include "../src/server/density_preset.hpp"
#include "../src/server/registries.hpp"
#include "../src/server/text_component.hpp"
#include <circuit/protocol/content.hpp>
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/auth/crypto.hpp>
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

// Decode just the level-seed value. Other properties use the existing literal
// syntax. A \u escape represents one UTF-16 code unit, even in a surrogate pair.
std::u16string level_seed_text(std::string_view input) {
    const auto length = protocol::utf16_units(input);
    if (!length) throw std::invalid_argument("level-seed must be UTF-8");
    std::u16string out;
    out.reserve(*length);
    const auto append = [&](std::uint32_t code) {
        if (code >= 0x10000) {
            code -= 0x10000;
            out.push_back(static_cast<char16_t>(0xd800 + (code >> 10)));
            code = 0xdc00 + (code & 0x3ff);
        }
        out.push_back(static_cast<char16_t>(code));
    };
    for (std::size_t i = 0; i < input.size();) {
        if (input[i] == '\\') {
            if (++i == input.size()) throw std::invalid_argument("unfinished escape in level-seed");
            if (input[i] == 'u') {
                ++i;
                std::uint16_t unit{};
                if (input.size() - i < 4 ||
                    std::from_chars(input.data() + i, input.data() + i + 4, unit, 16).ptr != input.data() + i + 4)
                    throw std::invalid_argument("invalid Unicode escape in level-seed");
                append(unit);
                i += 4;
                continue;
            }
            const auto control = std::string_view("tnrf").find(input[i]);
            if (control != std::string_view::npos) {
                append("\t\n\r\f"[control]);
                ++i;
                continue;
            }
        }
        // The protocol validator above checked UTF-8 lengths and scalar values.
        const auto lead = static_cast<unsigned char>(input[i++]);
        if (lead < 0x80) append(lead);
        else {
            const unsigned n = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            std::uint32_t code = lead & (0x3f >> n);
            for (unsigned j = 0; j < n; ++j) code = (code << 6) | (input[i++] & 0x3f);
            append(code);
        }
    }
    return out;
}

// Java 21 Long.parseLong uses Character.digit(char, 10) for each UTF-16
// unit. Each group below is ten consecutive Unicode decimal digits.
int decimal_digit(char16_t unit) {
    if (unit < 128) return unit >= '0' && unit <= '9' ? unit - '0' : -1;
    static constexpr std::uint16_t starts[]{
        0x0660, 0x06f0, 0x07c0, 0x0966, 0x09e6, 0x0a66, 0x0ae6, 0x0b66, 0x0be6,
        0x0c66, 0x0ce6, 0x0d66, 0x0de6, 0x0e50, 0x0ed0, 0x0f20, 0x1040, 0x1090,
        0x17e0, 0x1810, 0x1946, 0x19d0, 0x1a80, 0x1a90, 0x1b50, 0x1bb0, 0x1c40,
        0x1c50, 0xa620, 0xa8d0, 0xa900, 0xa9d0, 0xa9f0, 0xaa50, 0xabf0, 0xff10,
    };
    const auto after = std::ranges::upper_bound(starts, unit);
    if (after == std::begin(starts) || unit - after[-1] >= 10) return -1;
    return unit - after[-1];
}

std::uint64_t level_seed(std::string_view input) {
    const auto units = level_seed_text(input);
    std::u16string_view text{units};
    while (!text.empty() && text.front() <= 0x20) text.remove_prefix(1);
    while (!text.empty() && text.back() <= 0x20) text.remove_suffix(1);
    if (text.empty()) {
        const auto bytes = auth::random_bytes(8);
        std::uint64_t value{};
        for (auto byte : bytes) value = (value << 8) | std::to_integer<unsigned>(byte);
        return value;
    }

    const bool negative = text.front() == '-';
    const auto digits = text.substr(negative || text.front() == '+' ? 1 : 0);
    const std::uint64_t limit = (std::uint64_t{1} << 63) - !negative;
    std::uint64_t magnitude{};
    bool numeric = !digits.empty();
    for (auto unit : digits) {
        const int digit = decimal_digit(unit);
        if (digit < 0 || magnitude > (limit - digit) / 10) {
            numeric = false;
            break;
        }
        magnitude = magnitude * 10 + digit;
    }
    if (numeric) return negative ? -magnitude : magnitude;

    // String.hashCode wraps at 32 bits. Widen its signed result to a world seed.
    std::uint32_t hash{};
    for (auto unit : text) hash = 31 * hash + unit;
    return static_cast<std::uint64_t>(static_cast<std::int32_t>(hash));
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
    bool features{};
    std::vector<std::string> sets{};
    bool scalar{};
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
    const bool features = field(*json, "features", Json::Kind::boolean).as_bool();
    if (field(*json, "lakes", Json::Kind::boolean).as_bool())
        throw std::invalid_argument("flat generation does not support lakes");
    gameplay::StructureSettings selection;
    if (const auto* refs = json->find("structure_overrides")) {
        const auto put = [&](const Json& item) {
            if (item.kind() != Json::Kind::string || selection.flat_sets.size() >= gameplay::StructureSettings::max_sets)
                throw std::invalid_argument("expected bounded structure set IDs");
            auto id = item.as_string();
            if (!id.contains(':')) id = "minecraft:" + id;
            selection.flat_sets.push_back(std::move(id));
        };
        if (refs->kind() == Json::Kind::array) {
            for (const auto& item : refs->items()) put(item);
        } else {
            put(*refs);
            selection.scalar = true;
        }
        if (!selection.valid() || (!selection.flat_sets.empty() && (features || layers.empty())))
            throw std::invalid_argument("invalid or incompatible flat structure sets");
    }
    if (layers.empty()) {
        if (biome != "minecraft:the_void") throw std::invalid_argument("empty layers require minecraft:the_void");
        return {{}, biome, gameplay::VoidPreset{structures, features}};
    }
    if (!structures) throw std::invalid_argument("positive flat layers require explicit structure_overrides");
    gameplay::FlatLayers result;
    result.reserve(layers.size());
    for (const auto& layer : layers) {
        if (layer.members().size() != 2) throw std::invalid_argument("a flat layer needs exactly block and height");
        const auto& block = field(layer, "block", Json::Kind::string).as_string();
        const auto height = field(layer, "height", Json::Kind::number).as_number();
        if (height < 1 || height > INT32_MAX) throw std::invalid_argument("flat layer height outside supported range");
        result.push_back({block, static_cast<std::int32_t>(height)});
    }
    return {std::move(result), biome, {}, features, std::move(selection.flat_sets), selection.scalar};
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

std::string Config::query_map() const {
    auto path = world.lexically_normal();
    if (!path.has_filename()) path = path.parent_path();
    const auto name = path.filename().string();
    return name.empty() || name == "." || name == ".." ? "world" : name;
}

namespace {
// Objects may have single quotes and bare names ({text:'x'}) in the
// properties of an official 1.21.4 server.
std::string strict_json(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == '"' || c == '\'') {
            out += '"';
            for (++i; i < text.size() && text[i] != c; ++i) {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    if (text[++i] != '\'') out += '\\';
                } else if (text[i] == '"') out += '\\';
                out += text[i];
            }
            if (i == text.size()) return std::string(text); // open
            out += '"';
            ++i;
            continue;
        }
        const auto end = std::min(text.find_first_of(" \t{}[]:,\"'", i), text.size());
        const auto word = text.substr(i, end - i);
        if (word.empty()) {
            out += c;
            ++i;
            continue;
        }
        const auto after = text.find_first_not_of(" \t", end);
        if (after != text.npos && text[after] == ':') out.append("\"").append(word).append("\"");
        else out += word;
        i = end;
    }
    return out;
}
} // namespace

std::optional<net::ResourcePackOffer> Config::ClientPack::resolve(std::int32_t protocol) const {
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
    std::optional<protocol::nbt::Tag> form;
    if (given(prompt)) {
        auto component = Json::parse(*prompt);
        if (!component && protocol == 769 && prompt->starts_with('{')) component = Json::parse(strict_json(*prompt));
        if (!component) throw std::invalid_argument("expected a JSON text component in resource-pack-prompt");
        if (component->kind() == Json::Kind::string) message = component->as_string();
        else if (component->kind() == Json::Kind::object && component->members().size() == 1) {
            const auto* text = component->find("text");
            if (text && text->kind() == Json::Kind::string) message = text->as_string();
        }
        if (!message) {
            form = server::text::read(*component, *protocol::ContentTables::for_protocol(protocol), nullptr, true);
            if (!form) throw std::invalid_argument("expected a text component in resource-pack-prompt");
        }
    }
    auto offer = net::make_resource_pack_offer(*url, id.value_or(""), sha1.value_or(""), required.value_or(false), std::move(message));
    offer.component = std::move(form);
    return offer;
}

void Config::set(std::string_view key, const std::string& value) {
    const auto once = [&](auto& field, auto parsed) {
        if (field) throw std::invalid_argument("duplicate " + std::string(key));
        field = std::move(parsed);
    };
    if (const auto it = inherited.find(key); it != inherited.end()) {
        inherited.erase(it);
        if (key == "white-list") whitelist.reset();
        else if (key == "player-idle-timeout") idle_minutes.reset();
        else if (key == "resource-pack") client_pack.url.reset();
        else if (key == "resource-pack-id") client_pack.id.reset();
        else if (key == "resource-pack-sha1") client_pack.sha1.reset();
        else if (key == "resource-pack-prompt") client_pack.prompt.reset();
        else if (key == "require-resource-pack") client_pack.required.reset();
    }
    if (key == "accepts-transfers") {
        accepts_transfers = choice(value, {"false", "true"}) == 1;
        return;
    }
    if (key == "bug-report-link") {
        if (!value.empty()) {
            const std::string_view url(value);
            const auto prefix = url.starts_with("https://") ? 8U : url.starts_with("http://") ? 7U : 0U;
            if (!prefix || url.substr(prefix).find_first_of("/?#") == 0 || url.size() == prefix ||
                std::ranges::any_of(url, [](unsigned char ch) { return ch <= 32 || ch == 127 || ch == 92; }))
                throw std::invalid_argument("expected an HTTP(S) URL for bug-report-link");
            protocol::Writer().string(value);
        }
        bug_report_link = value;
        return;
    }
    if (key == "resource-pack") return once(client_pack.url, value);
    if (key == "resource-pack-id") return once(client_pack.id, value);
    if (key == "resource-pack-sha1") return once(client_pack.sha1, value);
    if (key == "resource-pack-prompt") return once(client_pack.prompt, value);
    if (key == "require-resource-pack") return once(client_pack.required, choice(value, {"false", "true"}) == 1);
    if (value.empty() && key != "motd" && key != "level-seed") throw std::invalid_argument("missing value for " + std::string(key));
    if (key == "bind-address") address = value;
    else if (key == "port") port = number<std::uint16_t>(value, 0, 65535);
    else if (key == "allow-local-commands") allow_local_commands = choice(value, {"false", "true"}) == 1;
    else if (key == "enable-command-block") command_blocks = choice(value, {"false", "true"}) == 1;
    else if (key == "on-fault") contain_faults = choice(value, {"stop", "contain"}) == 1;
    else if (key == "allow-flight") allow_flight = choice(value, {"false", "true"}) == 1;
    else if (key == "player-rules") {
        const auto mode = choice(value, {"false", "true", "v15", "survival"});
        player_rules = mode != 0;
        use_v15 = mode >= 2;
        survival_defaults = mode == 3;
    } else if (key == "entity-namespace") entity_namespace = world_namespace(value);
    else if (key == "game-version") version = value;
    else if (key == "motd") motd = value;
    else if (key == "enable-query") enable_query = choice(value, {"false", "true"}) == 1;
    else if (key == "query.port") query_port = number<std::uint16_t>(value, 1, 65535);
    else if (key == "hide-online-players") hide_online_players = choice(value, {"false", "true"}) == 1;
    else if (key == "online-mode") offline = choice(value, {"true", "false"}) == 1;
    else if (key == "enforce-secure-profile") enforce_secure_profile = choice(value, {"false", "true"}) == 1;
    else if (key == "white-list") return once(whitelist, choice(value, {"false", "true"}) == 1);
    else if (key == "enforce-whitelist") enforce_whitelist = choice(value, {"false", "true"}) == 1;
    else if (key == "op-permission-level") op_level = number<std::uint8_t>(value, 0, 4);
    else if (key == "player-idle-timeout") return once(idle_minutes, number<std::int32_t>(value, 0, INT32_MAX));
    else if (key == "enable-status") status = choice(value, {"false", "true"}) == 1;
    else if (key == "rate-limit") rate_limit = number<std::int32_t>(value, 0, INT32_MAX);
    else if (key == "spawn-protection") spawn_protection = number<std::int32_t>(value, 0, INT32_MAX);
    else if (key == "entity-broadcast-range-percentage") broadcast_range = number(value, 10, 1000);
    else if (key == "force-game-mode") force_game_mode = choice(value, {"false", "true"}) == 1;
    else if (key == "game-mode") game_mode = choice(value, {"survival", "creative", "adventure", "spectator"});
    else if (key == "hardcore") host_rules.hardcore = choice(value, {"false", "true"}) == 1;
    else if (key == "pvp") host_rules.pvp = choice(value, {"false", "true"}) == 1;
    else if (key == "allow-nether") host_rules.nether = choice(value, {"false", "true"}) == 1;
    else if (key == "max-world-size") host_rules.size = number(value, 1, contracts::HostRules::max_size);
    else if (key == "max-chained-neighbor-updates") host_rules.chain = number<std::int32_t>(value, INT32_MIN, INT32_MAX);
    else if (key == "difficulty") difficulty = choice(value, {"peaceful", "easy", "normal", "hard"});
    else if (key == "max-players") players = number(value, 1, 10000);
    else if (key == "max-connections") connections = number<std::size_t>(value, 1, 100000);
    else if (key == "max-logins-per-address") waiting_per_address = number<std::size_t>(value, 0, 100000);
    else if (key == "max-queued-bytes") queued_bytes = number<std::size_t>(value, 65536, 1 << 30);
    else if (key == "view-distance") view = number<std::uint8_t>(value, 2, 32);
    else if (key == "simulation-distance") simulation = number<std::uint8_t>(value, 1, 8);
    else if (key == "compression-threshold") compression = number(value, -1, 1 << 20);
    else if (key == "pause-when-empty-seconds") pause_seconds = number(value, INT32_MIN, INT32_MAX);
    else if (key == "login-timeout") login_timeout = number(value, 1, 600);
    else if (key == "keep-alive-timeout") keep_alive_timeout = number(value, 1, 600);
    else if (key == "world-directory") world = value;
    else if (key == "bonus-chest") {
        if (bonus_chest) throw std::invalid_argument("duplicate bonus-chest");
        bonus_chest = choice(value, {"false", "true"}) == 1;
    }
    else if (key == "spawn-water-ambient") {
        if (spawn_water_ambient) throw std::invalid_argument("duplicate spawn-water-ambient");
        spawn_water_ambient = choice(value, {"false", "true"}) == 1;
    }
    else if (key == "spawn-monsters") {
        if (spawn_monsters) throw std::invalid_argument("duplicate spawn-monsters");
        spawn_monsters = choice(value, {"false", "true"}) == 1;
    }
    else if (key == "experimental-passive-spawning") {
        if (passive_spawning) throw std::invalid_argument("duplicate experimental-passive-spawning");
        passive_spawning = choice(value, {"false", "true"}) == 1;
    }
    else if (key == "omit-pristine-columns") omit_pristine_columns = choice(value, {"false", "true"}) == 1;
    else if (key == "autosave-ticks") autosave = number(value, 20, 1728000);
    else if (key == "log-sync-ticks") sync = number(value, 1, 1200);
    else if (key == "vanilla-server-jar") packs.vanilla_jar = value;
    else if (key == "biome-reports") {
        if (!packs.biome_reports.empty() || value.empty()) throw std::invalid_argument("choose one biome reports directory");
        packs.biome_reports = value;
    }
    else if (key == "builtin-pack") {
        // Repeatable like data-pack, in the order of initial-enabled-packs.
        const auto both = builtin_pack.empty() ? std::string(value) : builtin_pack + '+' + std::string(value);
        if (value.empty() || !data::same_experiments(both, both) || std::ranges::contains(data::split_experiments(builtin_pack), value))
            throw std::invalid_argument("choose each built-in pack once");
        builtin_pack = both;
    } else if (key == "data-pack") packs.packs.emplace_back(value);
    else if (key == "floor-y") {
        floor_y = number(value, -2048, 2047);
        explicit_floor = true;
    } else if (key == "level-type") {
        if (flat_type || !density_preset.empty()) throw std::invalid_argument("duplicate level-type");
        if (value == "minecraft:flat") flat_type = true;
        else if (server::world_preset_name(value)) density_preset = value;
        else throw std::invalid_argument("expected minecraft:flat, a supported built-in level type or a custom world preset");
    } else if (key == "generate-structures") {
        if (generate_structures) throw std::invalid_argument("duplicate generate-structures");
        generate_structures = choice(value, {"false", "true"}) == 1;
    } else if (key == "generator-settings") {
        if (void_preset || !flat_layers.empty()) throw std::invalid_argument("duplicate generator-settings");
        auto settings = parse_flat_settings(value);
        flat_layers = std::move(settings.layers);
        flat_biome = std::move(settings.biome);
        void_preset = settings.void_preset;
        flat_features = settings.features;
        structure_sets = std::move(settings.sets);
        scalar_structure_set = settings.scalar;
    } else if (key == "seed" || key == "level-seed") {
        const auto source = key == "seed" ? SeedSource::numeric : SeedSource::level;
        if (seed_source != SeedSource::implicit && seed_source != source)
            throw std::invalid_argument("choose either seed or level-seed");
        seed = source == SeedSource::level ? level_seed(value)
                                          : static_cast<std::uint64_t>(number<std::int64_t>(value, INT64_MIN, INT64_MAX));
        seed_source = source;
    } else if (key.starts_with("game-rule.") && key.size() > 10)
        rules[std::string(key.substr(10))] = value == "true" ? 1 : value == "false" ? 0 : number(value, INT32_MIN, INT32_MAX);
    else throw std::invalid_argument("unknown config key " + std::string(key));
}

void Config::apply_survival_defaults() {
    if (!survival_defaults) return;
    if (!entity_namespace) throw std::invalid_argument("player-rules=survival requires a stable entity-namespace UUID");
    if (packs.vanilla_jar.empty()) throw std::invalid_argument("player-rules=survival requires vanilla-server-jar for " + version);
    if (packs.biome_reports.empty()) throw std::invalid_argument("player-rules=survival requires biome-reports for " + version);
    if (density_preset.empty()) density_preset = "minecraft:normal";
    if (!server::builtin_world_preset(density_preset) || flat_type || explicit_floor || void_preset || !flat_layers.empty())
        throw std::invalid_argument("player-rules=survival requires a built-in noise preset without floor-y or generator-settings");
    if (!generate_structures) generate_structures = !bonus_chest.value_or(false);
    if (!spawn_monsters) spawn_monsters = true;
    if (!spawn_water_ambient) spawn_water_ambient = true;
    if (!passive_spawning) passive_spawning = true;
    survival_defaults = false;
}

// Used at both initial selection and recovery, when level-type may be
// omitted and the saved name is the only description of the generator.
bool Config::preset_source(std::string_view name) const {
    if (server::builtin_world_preset(name))
        return use_v15 && !packs.vanilla_jar.empty() && !packs.biome_reports.empty() &&
            (builtin_pack.empty() || server::world_experiment(builtin_pack));
    return builtin_pack.empty() && server::density_preset_name(name) && !packs.packs.empty();
}

const contracts::VersionBundle& Config::bundle() const {
    // Validate the whole preset without turning defaults into explicit
    // overrides. On recovery the checkpoint supplies the omitted values.
    if (survival_defaults) {
        auto fresh = *this;
        fresh.apply_survival_defaults();
        return fresh.bundle();
    }
    (void)client_pack.resolve(protocol());
    if (allow_local_commands && (!offline || (address != "127.0.0.1" && address != "::1")))
        throw std::invalid_argument("allow-local-commands requires offline login and a loopback address");
    if (player_rules && !entity_namespace) throw std::invalid_argument("--player-rules requires --entity-namespace");
    if (use_v15 && !player_rules) throw std::invalid_argument("v15 requires player rules");
    if (command_blocks && !use_v15) throw std::invalid_argument("enable-command-block requires --player-rules=v15");
    if (host_rules != contracts::HostRules{} && !use_v15)
        throw std::invalid_argument("hardcore, pvp, allow-nether, max-world-size and max-chained-neighbor-updates require --player-rules=v15");
    if (force_game_mode && !use_v15) throw std::invalid_argument("force-game-mode requires --player-rules=v15");
    if (game_mode > 3) throw std::invalid_argument("unknown game mode");
    if (game_mode == 3 && !use_v15)
        throw std::invalid_argument("spectator requires --player-rules=v15");
    if (game_mode == 2 && !use_v15) throw std::invalid_argument("adventure requires --player-rules=v15");
    if (generate_structures.value_or(false) || !structure_sets.empty() || scalar_structure_set) {
        const gameplay::StructureSettings selection{generate_structures.value_or(false), false,
                                                    structure_sets, scalar_structure_set};
        const bool flat = flat_type && !flat_layers.empty() && density_preset.empty() &&
                          !structure_sets.empty() && !packs.packs.empty();
        const bool spatial = !flat_type && !density_preset.empty() && structure_sets.empty() &&
            (server::builtin_world_preset(density_preset) ? preset_source(density_preset) :
             packs.vanilla_jar.empty() && packs.packs.size() == 1);
        if (!use_v15 || (!flat && !spatial) || void_preset || flat_features || bonus_chest.value_or(false) ||
            (!builtin_pack.empty() && !server::builtin_world_preset(density_preset)) || !selection.valid())
            throw std::invalid_argument("structures require v15 and either explicit flat sets or one verified spatial generator");
    }
    if (bonus_chest.value_or(false) && !use_v15)
        throw std::invalid_argument("bonus-chest requires --player-rules=v15");
    if (spawn_water_ambient.value_or(false) && !use_v15)
        throw std::invalid_argument("spawn-water-ambient requires --player-rules=v15");
    if (spawn_monsters.value_or(false) && !use_v15)
        throw std::invalid_argument("spawn-monsters requires --player-rules=v15");
    if (passive_spawning.value_or(false) && (!use_v15 || flat_biome != "minecraft:plains" || flat_features ||
            void_preset || (!builtin_pack.empty() && !server::builtin_world_preset(density_preset)) ||
            (density_preset.empty() && !packs.packs.empty())))
        throw std::invalid_argument("experimental-passive-spawning requires v15 plains or a spatial biome profile");
    const auto rules_id = use_v15 ? contracts::portal_rules :
                          player_rules ? contracts::player_rules : contracts::identity_rules;
    const auto selected = entity_namespace ? contracts::BundleRegistry::select_for_replay(version, rules_id)
                                           : contracts::BundleRegistry::select_for_simulation(version);
    if (!selected) throw std::invalid_argument("no executable rules for " + version);
    const auto& b = **selected;
    if (!density_preset.empty() &&
        (!preset_source(density_preset) || flat_type || explicit_floor || flat_features || !flat_layers.empty() || void_preset))
        throw std::invalid_argument(server::builtin_world_preset(density_preset)
            ? "built-in noise presets require v15, vanilla-server-jar, biome-reports and no generator overrides"
            : "custom world presets require an external pack and no generator overrides");
    if (flat_features && (packs.packs.empty() || flat_layers.empty() || flat_layers.back().block != "minecraft:dirt" ||
                          void_preset || !builtin_pack.empty()))
        throw std::invalid_argument("flat tree features require a data pack and a dirt surface");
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
    if (host_rules != gameplay::limited_updates(host_rules))
        throw std::invalid_argument("max-chained-neighbor-updates must be between 0 and " +
                                    std::to_string(contracts::HostRules::default_chain));
    for (const auto& [name, value] : rules) {
        if (const auto limit = gameplay::rule_work_limit(name); value > limit)
            throw std::invalid_argument("Circuit limits game-rule." + name + " to " + std::to_string(limit));
        if (!gameplay::check_game_rule(b, {name, value}, data::selects_experiment(builtin_pack, "minecart_improvements")))
            throw std::invalid_argument("invalid game-rule." + name);
    }
    return b;
}

Config parse_config(std::string_view text, Config config) {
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

Config load_config(const std::filesystem::path& path, Config base) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::invalid_argument("cannot open config " + path.string());
    return parse_config(std::string(std::istreambuf_iterator<char>(input), {}), std::move(base));
}
} // namespace circuit::app
