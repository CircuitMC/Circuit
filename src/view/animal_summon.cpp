// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_summon.hpp"
#include <charconv>
#include <cmath>
#include <string>

namespace circuit::view {
using namespace contracts;

std::optional<AnimalSpecies> summon_species(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "chicken") return AnimalSpecies::chicken;
    if (name == "cow") return AnimalSpecies::cow;
    if (name == "sheep") return AnimalSpecies::sheep;
    return {};
}

namespace {
bool coordinate(std::string_view token, double& v, bool center) {
    if (token.empty() || token.find_first_not_of("-.0123456789") != std::string_view::npos) return false;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), v, std::chars_format::fixed);
    if (error != std::errc{} || end != token.data() + token.size() || !std::isfinite(v)) return false;
    if (center && !token.contains('.')) v += 0.5;
    return true;
}

bool timer(std::string_view token, std::int32_t& v) {
    if (token.empty()) return false;
    const auto digits = token.substr(token.starts_with('-') ? 1 : 0);
    if (digits.size() > 1 && digits.starts_with('0')) return false;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), v);
    return error == std::errc{} && end == token.data() + token.size();
}

std::string_view trim(std::string_view field) {
    while (field.starts_with(' ')) field.remove_prefix(1);
    while (field.ends_with(' ')) field.remove_suffix(1);
    return field;
}

// Only the flat scalar fields of a stationary animal can be represented.
// Reject repeated names even when the two values happen to agree.
bool attributes(SpawnAnimal& spawn, bool modern, std::string_view data) {
    if (!data.starts_with('{') || !data.ends_with('}')) return false;
    data = data.substr(1, data.size() - 2);
    const bool sheep = spawn.species == AnimalSpecies::sheep;
    bool no_ai{}, no_gravity{}, persistent{}, age{}, love{}, color{}, sheared{}, variant{};
    for (;;) {
        const auto comma = data.find(',');
        const auto field = data.substr(0, comma);
        const auto colon = field.find(':');
        if (colon == std::string_view::npos) return false;
        const auto name = trim(field.substr(0, colon));
        const auto value = trim(field.substr(colon + 1));
        if (name == "NoAI" && !no_ai && value == "1b") no_ai = true;
        else if (name == "NoGravity" && !no_gravity && value == "1b") no_gravity = true;
        else if (name == "PersistenceRequired" && !persistent && value == "1b") persistent = true;
        else if (name == "Age" && !age && timer(value, spawn.age)) age = true;
        else if (name == "InLove" && !love && timer(value, spawn.in_love)) love = true;
        else if (name == "EggLayTime" && !spawn.egg_lay_time) {
            std::int32_t time{};
            if (!timer(value, time)) return false;
            spawn.egg_lay_time = time;
        } else if (sheep && name == "Color" && !color && value == "0b") color = true;
        else if (sheep && name == "Sheared" && !sheared && value == "0b") sheared = true;
        else if (modern && !sheep && name == "variant" && !variant && value == "\"minecraft:temperate\"") variant = true;
        else return false;
        if (comma == std::string_view::npos) break;
        data.remove_prefix(comma + 1);
    }
    return no_ai && no_gravity && persistent && valid_animal(spawn.species, spawn.egg_lay_time.has_value());
}
} // namespace

std::optional<SpawnAnimal> stationary_summon(const VersionBundle& bundle, AnimalSpecies species,
                                             std::span<const std::string_view> arguments) {
    if (arguments.size() < 4) return {};
    SpawnAnimal spawn{.species = species, .position = {}};
    auto& pos = spawn.position;
    if (!coordinate(arguments[0], pos.x, true) || !coordinate(arguments[1], pos.y, false) ||
        !coordinate(arguments[2], pos.z, true) || !within_border(pos) || !bundle.world.contains_position_y(pos.y))
        return {};
    std::string data(arguments[3]);
    for (auto part : arguments.subspan(4)) {
        data += ' ';
        data += part;
    }
    if (!attributes(spawn, bundle.protocol == 772, data)) return {};
    return spawn;
}

} // namespace circuit::view
