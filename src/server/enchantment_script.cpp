// SPDX-License-Identifier: AGPL-3.0-only
#include "enchantment_script.hpp"
#include "wire.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <cmath>
#include <format>

namespace circuit::server {
namespace {
using auth::Json;
using gameplay::enchantments::LevelValue;
using gameplay::enchantments::Script;
using Lines = std::vector<std::string>;
using gameplay::enchantments::ScriptCall;
// One effect: its commands.
using Step = std::function<void(const ScriptCall&, Lines&)>;
using Made = std::expected<Step, std::string>;

std::string plain(const Json* j) {
    auto s = j && j->kind() == Json::Kind::string ? j->as_string() : std::string{};
    if (s.starts_with("minecraft:")) s.erase(0, 10);
    return s;
}
std::string identifier(const Json* j) {
    const auto s = j && j->kind() == Json::Kind::string ? j->as_string() : std::string{};
    return protocol::valid_identifier(s) ? s : std::string{};
}

// A predicate with the numbers that an enchantment's level gives.
std::optional<std::string> at_level(const Json& json, std::int32_t level, const LevelReader& value) {
    switch (json.kind()) {
    case Json::Kind::null: return "null";
    case Json::Kind::boolean: return json.as_bool() ? "true" : "false";
    case Json::Kind::number: return std::format("{}", json.as_number());
    case Json::Kind::string: return '"' + json_escape(json.as_string()) + '"';
    case Json::Kind::array: {
        std::string out = "[";
        for (const auto& item : json.items()) {
            const auto text = at_level(item, level, value);
            if (!text) return {};
            if (out.size() > 1) out += ',';
            out += *text;
        }
        return out + ']';
    }
    case Json::Kind::object: break;
    }
    if (plain(json.find("type")) == "enchantment_level") {
        const auto* amount = json.find("amount");
        const auto read = amount ? value(*amount) : std::nullopt;
        if (!read) return {};
        return std::format("{}", read->at(level));
    }
    // Only an attack has a source of damage and a second entity.
    if (plain(json.find("condition")) == "damage_source_properties") return {};
    if (json.find("condition") && json.find("entity") && plain(json.find("entity")) != "this") return {};
    std::string out = "{";
    for (const auto& [key, member] : json.members()) {
        const auto text = at_level(member, level, value);
        if (!text) return {};
        if (out.size() > 1) out += ',';
        out += '"' + json_escape(key) + "\":" + *text;
    }
    return out + '}';
}

bool has_chance(const Json& json) {
    if (plain(json.find("condition")).contains("random_chance")) return true;
    return std::ranges::any_of(json.items(), has_chance) ||
           std::ranges::any_of(json.members(), [](const auto& m) { return has_chance(m.second); });
}

std::optional<std::string> block_text(const Json* provider) {
    if (!provider || plain(provider->find("type")) != "simple_state_provider") return {};
    const auto* state = provider->find("state");
    auto out = state ? identifier(state->find("Name")) : std::string{};
    if (out.empty()) return {};
    if (const auto* properties = state->find("Properties"); properties && !properties->members().empty()) {
        out += '[';
        for (const auto& [key, v] : properties->members()) {
            if (v.kind() != Json::Kind::string) return {};
            out += (out.ends_with('[') ? "" : ",") + key + '=' + v.as_string();
        }
        out += ']';
    }
    return out;
}

std::optional<std::string> place(const Json* offset) {
    if (!offset) return "~ ~ ~";
    if (offset->kind() != Json::Kind::array || offset->items().size() != 3) return {};
    std::string out;
    for (const auto& n : offset->items()) {
        if (n.kind() != Json::Kind::number || n.as_number() != std::trunc(n.as_number()) || std::abs(n.as_number()) > 4096) return {};
        out += std::format("{}~{}", out.empty() ? "" : " ", static_cast<int>(n.as_number()));
    }
    return out;
}

// A number of an effect: fixed, or even between two.
struct Spread {
    float from{}, to{};
    [[nodiscard]] float at(const ScriptCall& call) const { return to > from ? from + call.draw() * (to - from) : from; }
};
std::optional<Spread> spread(const Json* j, std::optional<float> missing) {
    if (!j) return missing ? std::optional(Spread{*missing, *missing}) : std::nullopt;
    const auto number = [](const Json* v) -> std::optional<float> {
        if (!v || v->kind() != Json::Kind::number || !std::isfinite(v->as_number())) return {};
        return static_cast<float>(v->as_number());
    };
    if (const auto fixed = number(j)) return Spread{*fixed, *fixed};
    if (j->kind() != Json::Kind::object) return {};
    if (const auto fixed = number(j->find("value")); fixed && plain(j->find("type")) == "constant") return Spread{*fixed, *fixed};
    const auto low = number(j->find("min_inclusive")), high = number(j->find("max_exclusive"));
    if (plain(j->find("type")) != "uniform" || !low || !high) return {};
    return Spread{*low, *high};
}

// Where a particle begins on one axis, from the feet.
struct Position {
    bool box{};
    float offset{};
    [[nodiscard]] float at(const ScriptCall& call, float size, float middle) const { return offset + (box ? (call.draw() + middle) * size : 0.0f); }
};
std::optional<Position> position(const Json* j) {
    const auto type = j ? plain(j->find("type")) : std::string{};
    const auto offset = j ? spread(j->find("offset"), 0.0f) : std::nullopt, scale = j ? spread(j->find("scale"), 1.0f) : std::nullopt;
    if ((type != "entity_position" && type != "in_bounding_box") || !offset || !scale || scale->from != 1 || scale->to != 1) return {};
    return Position{type == "in_bounding_box", offset->from};
}
std::optional<Spread> velocity(const Json* j) {
    if (!j) return Spread{};
    const auto moved = spread(j->find("movement_scale"), 0.0f);
    if (!moved || moved->from != 0) return {}; // no command knows the movement
    return spread(j->find("base"), 0.0f);
}

Made step(const Json& effect, const LevelReader& value, int depth = 0) {
    const auto type = plain(effect.find("type"));
    const auto refused = std::unexpected(type.empty() ? std::string("an effect without a type") : "the effect " + type);
    const auto number = [&](const char* key) -> std::optional<LevelValue> {
        const auto* v = effect.find(key);
        return v ? value(*v) : std::nullopt;
    };
    if (type == "all_of") {
        const auto* parts = effect.find("effects");
        if (!parts || parts->kind() != Json::Kind::array || depth > 8) return refused;
        std::vector<Step> steps;
        for (const auto& part : parts->items()) {
            auto read = step(part, value, depth + 1);
            if (!read) return read;
            steps.push_back(std::move(*read));
        }
        return [steps](const ScriptCall& call, Lines& out) {
            for (const auto& each : steps) each(call, out);
        };
    }
    if (type == "run_function") {
        const auto name = identifier(effect.find("function"));
        if (name.empty()) return refused;
        return [name](const ScriptCall&, Lines& out) { out.push_back("function " + name); };
    }
    if (type == "apply_mob_effect") {
        // A command counts whole seconds.
        const auto name = identifier(effect.find("to_apply"));
        const auto low = number("min_duration"), high = number("max_duration"), least = number("min_amplifier"), most = number("max_amplifier");
        if (name.empty() || !low || !high || !least || !most) return refused;
        return [=](const ScriptCall& call, Lines& out) {
            const auto between = [&](const LevelValue& a, const LevelValue& b) {
                const auto from = a.at(call.level), to = b.at(call.level);
                return to > from ? from + call.draw() * (to - from) : from;
            };
            const auto seconds = std::lround(std::clamp(between(*low, *high), 1.0f, 1e6f));
            const auto power = std::lround(std::clamp(between(*least, *most), 0.0f, 255.0f));
            out.push_back(std::format("effect give @s {} {} {}", name, seconds, power));
        };
    }
    if (type == "damage_entity") {
        const auto name = identifier(effect.find("damage_type"));
        const auto low = number("min_damage"), high = number("max_damage");
        if (name.empty() || !low || !high) return refused;
        return [=](const ScriptCall& call, Lines& out) {
            const auto from = low->at(call.level), to = high->at(call.level);
            const auto amount = to > from ? from + call.draw() * (to - from) : from;
            if (amount >= 0) out.push_back(std::format("damage @s {} {} by {}", amount, name, call.owner));
        };
    }
    if (type == "play_sound") {
        const auto* sound = effect.find("sound");
        const auto name = identifier(sound && sound->kind() == Json::Kind::object ? sound->find("sound_id") : sound);
        const auto volume = spread(effect.find("volume"), {}), pitch = spread(effect.find("pitch"), {});
        if (name.empty() || !volume || !pitch) return refused;
        return [=](const ScriptCall& call, Lines& out) {
            const auto loud = volume->at(call), high = pitch->at(call);
            out.push_back(std::format("playsound {} {} @a ~ ~ ~ {} {}", name, call.category, loud, high));
        };
    }
    if (type == "spawn_particles") {
        const auto* particle = effect.find("particle");
        const auto name = particle ? identifier(particle->find("type")) : std::string{};
        const auto speed = spread(effect.find("speed"), 1.0f);
        const auto flat = position(effect.find("horizontal_position")), up = position(effect.find("vertical_position"));
        const auto along = velocity(effect.find("horizontal_velocity")), rise = velocity(effect.find("vertical_velocity"));
        if (name.empty() || !speed || !flat || !up || !along || !rise) return refused;
        // Options go along as they are: JSON of numbers, texts and lists
        // is also SNBT.
        std::string options;
        for (const auto& [key, v] : particle->members())
            if (key != "type") options += (options.empty() ? "{" : ",") + key + ':' + at_level(v, 1, value).value_or("0");
        if (!options.empty()) options += '}';
        return [=](const ScriptCall& call, Lines& out) {
            const auto x = flat->at(call, call.width, -0.5f), y = up->at(call, call.height, 0.0f), z = flat->at(call, call.width, -0.5f);
            const auto dx = along->at(call), dy = rise->at(call), dz = along->at(call);
            out.push_back(std::format("particle {}{} ~{:.5f} ~{:.5f} ~{:.5f} {:.5f} {:.5f} {:.5f} {:.5f} 0", name, options, x, y, z, dx, dy, dz, speed->at(call)));
        };
    }
    if (type == "summon_entity") {
        const auto name = identifier(effect.find("entity"));
        const auto* joins = effect.find("join_team");
        if (name.empty() || (joins && joins->as_bool())) return refused;
        return [name](const ScriptCall&, Lines& out) { out.push_back("summon " + name + " ~ ~ ~"); };
    }
    if (type == "replace_block") {
        const auto block = block_text(effect.find("block_state")), at = place(effect.find("offset"));
        if (!block || !at) return refused;
        std::string test;
        if (const auto* predicate = effect.find("predicate")) {
            const auto* blocks = predicate->find("blocks");
            if (plain(predicate->find("type")) != "matching_blocks" || !blocks || blocks->kind() != Json::Kind::string || predicate->find("offset")) return refused;
            test = "execute if block " + *at + ' ' + blocks->as_string() + " run ";
        }
        return [line = test + "setblock " + *at + ' ' + *block](const ScriptCall&, Lines& out) { out.push_back(line); };
    }
    return refused;
}
} // namespace

std::expected<Script, std::string> enchantment_script(const Json& effect, const Json* requirements, const LevelReader& value) {
    auto read = step(effect, value);
    if (!read) return std::unexpected(read.error());
    if (!requirements) return [run = std::move(*read)](const ScriptCall& call) {
        Lines out;
        run(call, out);
        return out;
    };
    // Look once whether the level can be written into the requirement.
    if (!at_level(*requirements, 1, value)) return std::unexpected("its requirement");
    if (has_chance(*requirements) && plain(effect.find("type")) == "all_of")
        return std::unexpected("several effects with one chance");
    return [run = std::move(*read), test = *requirements, value](const ScriptCall& call) {
        Lines out;
        run(call, out);
        const auto text = at_level(test, call.level, value);
        for (auto& line : out) line = "execute if predicate " + text.value_or("{}") + " run " + line;
        return out;
    };
}
} // namespace circuit::server
