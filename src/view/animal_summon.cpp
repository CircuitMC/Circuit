// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_summon.hpp"
#include "summon_arguments.hpp"
#include <circuit/contracts/commands.hpp>

namespace circuit::view {
using namespace contracts;

std::optional<AnimalSpecies> summon_species(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "chicken") return AnimalSpecies::chicken;
    if (name == "cow") return AnimalSpecies::cow;
    if (name == "pig") return AnimalSpecies::pig;
    if (name == "sheep") return AnimalSpecies::sheep;
    return {};
}

namespace {
using summon_arguments::timer;

std::string_view trim(std::string_view field) {
    while (field.starts_with(' ')) field.remove_prefix(1);
    while (field.ends_with(' ')) field.remove_suffix(1);
    return field;
}

// A zero-speed animal must carry exactly one base override. Accept either
// field order, and reject extra entries, modifiers and conflicting values.
bool zero_speed(std::string_view value) {
    if (!value.starts_with('[') || !value.ends_with(']')) return false;
    value = trim(value.substr(1, value.size() - 2));
    if (!value.starts_with('{') || !value.ends_with('}')) return false;
    value = value.substr(1, value.size() - 2);
    bool id{}, base{};
    for (;;) {
        const auto comma = value.find(',');
        const auto field = value.substr(0, comma);
        const auto colon = field.find(':');
        if (colon == field.npos) return false;
        const auto key = trim(field.substr(0, colon));
        const auto arg = trim(field.substr(colon + 1));
        if (key == "id" && !id && arg == "\"minecraft:movement_speed\"") id = true;
        else if (key == "base" && !base && (arg == "0d" || arg == "0.0d")) base = true;
        else return false;
        if (comma == value.npos) break;
        value.remove_prefix(comma + 1);
    }
    return id && base;
}

// Only the exact zero-speed override can contain nested data.
// Unknown fields and repeated names are rejected, even for equal values.
bool attributes(SpawnAnimal& spawn, const VersionBundle& bundle, std::string_view data) {
    if (!data.starts_with('{') || !data.ends_with('}')) return false;
    data = data.substr(1, data.size() - 2);
    const bool sheep = spawn.species == AnimalSpecies::sheep;
    const bool pig = spawn.species == AnimalSpecies::pig;
    if (pig && (!bundle.rules || bundle.rules->id != portal_rules)) return false;
    std::optional<bool> no_ai, no_gravity;
    bool persistent{}, age{}, forced_age{}, love{}, color{}, sheared{}, variant{}, saddle{};
    for (;;) {
        const auto colon = data.find(':');
        if (colon == data.npos) return false;
        const auto name = trim(data.substr(0, colon));
        data.remove_prefix(colon + 1);
        const bool speed = name == "attributes";
        const auto end = speed ? data.find(']') : 0;
        if (end == data.npos) return false;
        const auto comma = data.find(',', end);
        const auto value = trim(data.substr(0, comma));
        if (name == "NoAI" && !no_ai && (value == "1b" || value == "0b")) no_ai = value == "1b";
        else if (speed && !spawn.controlled_cow && !spawn.controlled_livestock &&
                 bundle.rules && bundle.rules->id == portal_rules && zero_speed(value)) {
            if (spawn.species == AnimalSpecies::cow) spawn.controlled_cow = true;
            else spawn.controlled_livestock = true;
        }
        else if (name == "NoGravity" && !no_gravity && (value == "1b" || value == "0b")) no_gravity = value == "1b";
        else if (name == "ForcedAge" && !forced_age && value == "0") forced_age = true;
        else if (name == "PersistenceRequired" && !persistent && value == "1b") persistent = true;
        else if (name == "Age" && !age && timer(value, spawn.age)) age = true;
        else if (name == "InLove" && !love && timer(value, spawn.in_love)) love = true;
        else if (name == "EggLayTime" && !spawn.egg_lay_time) {
            std::int32_t time{};
            if (!timer(value, time)) return false;
            spawn.egg_lay_time = time;
        } else if (sheep && name == "Color" && !color && value.ends_with('b')) {
            std::int32_t dye{};
            if (value.starts_with('-') || !timer(value.substr(0, value.size() - 1), dye) || dye > 15) return false;
            if (dye && (!bundle.rules || bundle.rules->id != portal_rules)) return false;
            spawn.wool_color = static_cast<std::uint8_t>(dye);
            color = true;
        } else if (sheep && name == "Sheared" && !sheared && value == "0b") sheared = true;
        else if (pig && bundle.protocol == 769 && name == "Saddle" && !saddle && value == "0b") saddle = true;
        else if (bundle.protocol == 772 && !sheep && name == "variant" && !variant) {
            if (value == R"("minecraft:temperate")") spawn.variant = AnimalVariant::temperate;
            else if (!bundle.rules || bundle.rules->id != portal_rules) return false;
            else if (value == R"("minecraft:warm")") spawn.variant = AnimalVariant::warm;
            else if (value == R"("minecraft:cold")") spawn.variant = AnimalVariant::cold;
            else return false;
            variant = true;
        } else return false;
        if (comma == std::string_view::npos) break;
        data.remove_prefix(comma + 1);
    }
    if (!no_gravity || !persistent || !valid_animal(spawn.species, spawn.egg_lay_time.has_value())) return false;
    if (spawn.wool_color && !sheared) return false;
    if (!*no_gravity) {
        // Keep the walking profile explicit. Never infer it from a missing
        // flag, a default summon or an unrecognized movement attribute.
        if (!no_ai || spawn.controlled_cow || spawn.controlled_livestock ||
            !bundle.rules || bundle.rules->id != portal_rules) return false;
        if (spawn.species == AnimalSpecies::cow) spawn.mobile_cow = true;
        else {
            if (sheep && (!color || !sheared)) return false;
            spawn.mobile_livestock = true;
        }
    } else if (spawn.controlled_livestock) {
        // Preserve the stationary grammar. Active sheep explicitly name
        // their fleece and active chickens already require an egg timer.
        if (!no_ai || (sheep && (!color || !sheared))) return false;
    } else {
        if (forced_age && !pig) return false;
        if (!spawn.controlled_cow) return no_ai.value_or(false);
    }
    return !no_ai.value_or(false) && spawn.age >= 0 && spawn.in_love >= 0 && (!spawn.age || !spawn.in_love);
}
} // namespace

std::optional<SpawnAnimal> animal_summon(const VersionBundle& bundle, AnimalSpecies species,
                                         std::span<const std::string_view> arguments, DimensionId level,
                                         std::optional<Vec3> source) {
    if (arguments.empty() || arguments.size() == 3) {
        if (!bundle.rules || bundle.rules->id != portal_rules || level != DimensionId::overworld ||
            species == AnimalSpecies::sheep || (arguments.empty() && !source)) return {};
        Vec3 point = source.value_or(Vec3{});
        const auto read = [&](std::string_view part, double& value, bool center) {
            if (!part.starts_with('~')) return summon_arguments::coordinate(part, value, center);
            if (!source) return false;
            part.remove_prefix(1);
            double delta{};
            if (!part.empty() && !summon_arguments::coordinate(part, delta, false)) return false;
            value += delta;
            return true;
        };
        if (!arguments.empty() && (!read(arguments[0], point.x, true) || !read(arguments[1], point.y, false) ||
                                   !read(arguments[2], point.z, true))) return {};
        const SpawnAnimal request{.species = species, .position = point, .natural = true};
        if (!bundle.shape(level).contains_position_y(point.y) || !valid_player_extension(request, level)) return {};
        return request;
    }
    const auto input = summon_arguments::parse(bundle, arguments, level);
    if (!input) return {};
    SpawnAnimal spawn{.species = species, .position = input->position};
    if (!attributes(spawn, bundle, input->data)) return {};
    return spawn;
}

} // namespace circuit::view
