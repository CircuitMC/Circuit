// SPDX-License-Identifier: AGPL-3.0-only
#include "carvers.hpp"
#include "density_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <unordered_map>

namespace circuit::server::carving {
namespace {
using namespace density_json;

int anchor(const Json& entry, contracts::WorldShape shape) {
    if (entry.kind() != Kind::object || entry.members().size() != 1) unsupported("carver anchor");
    const auto& name = entry.members().front().first;
    if (name == "absolute") return integer(entry, name, -4064, 4062);
    const int gap = integer(entry, name, 0, 4062);
    if (name == "above_bottom") return shape.min_y + gap;
    if (name == "below_top") return shape.min_y + shape.height - 1 - gap;
    unsupported("carver anchor");
}

Height height(const Json& entry, contracts::WorldShape shape) {
    if (!entry.find("type")) return {anchor(entry, shape), 0, -1, true};
    const auto& id = text(entry, "type");
    if (id == "minecraft:constant" && entry.members().size() == 2)
        return {anchor(field(entry, "value"), shape), 0, -1, true};
    const int a = anchor(field(entry, "min_inclusive"), shape);
    const int b = anchor(field(entry, "max_inclusive"), shape);
    if (b < a) unsupported("inverted carver height interval");
    if (id == "minecraft:uniform" && entry.members().size() == 3) return {a, b};
    if (id == "minecraft:trapezoid" && entry.members().size() == (entry.find("plateau") ? 4u : 3u))
        return {a, b, entry.find("plateau") ? integer(entry, "plateau", 0, 8192) : 0};
    unsupported("carver height provider");
}

Scalar scalar(const Json& config, std::string_view key, double low = 0., double high = 16.) {
    const auto& value = field(config, key);
    if (value.kind() == Kind::number) return {static_cast<float>(number(config, key, low, high))};
    const auto read = [&](std::string_view id) { return static_cast<float>(number(value, id, low, high)); };
    const auto& kind = text(value, "type");
    if (kind == "minecraft:constant" && value.members().size() == 2) return {read("value")};
    if (kind == "minecraft:uniform" && value.members().size() == 3) {
        const float a = read("min_inclusive"), b = read("max_exclusive");
        if (!(a < b)) unsupported("empty carver float interval");
        return {a, b, 0.f, Scalar::Shape::uniform};
    }
    if (kind == "minecraft:trapezoid" && value.members().size() == 4) {
        const float a = read("min"), b = read("max");
        if (a > b) unsupported("inverted carver trapezoid");
        const auto plateau = static_cast<float>(number(value, "plateau", 0., b - a));
        return {a, b, plateau, Scalar::Shape::trapezoid};
    }
    unsupported("carver float provider");
}

std::uint8_t index(const std::vector<std::string>& materials, std::string_view name) {
    const auto it = std::ranges::find(materials, name);
    if (it == materials.end()) return 0;
    return static_cast<std::uint8_t>(it - materials.begin() + 1);
}

std::bitset<256> replaceable(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                             const std::vector<std::string>& materials, const Json& value) {
    std::bitset<256> slots;
    const auto include = [&](std::string_view name) {
        if (!gameplay::registry::find_block(bundle.schema.content_release, name))
            unsupported("unknown carver target");
        if (name == "minecraft:air") slots.set(0);
        else if (auto id = index(materials, name)) slots.set(id);
    };
    if (value.kind() == Kind::string) {
        const auto& ref = value.as_string();
        if (ref.starts_with('#')) {
            const auto* tag = packs.tag("block", std::string_view(ref).substr(1));
            if (!tag || tag->size() > 4096) unsupported("carver tag");
            for (const auto& block : *tag) include(block);
        } else include(ref);
    } else if (value.kind() == Kind::array && value.items().size() <= 4096) {
        for (const auto& target : value.items()) {
            if (target.kind() != Kind::string) unsupported("carver target");
            include(target.as_string());
        }
    } else unsupported("carver targets");
    return slots;
}

Config definition(const contracts::VersionBundle& bundle, const data::DataPacks& packs, const std::string& name,
                  const std::vector<std::string>& materials, contracts::WorldShape shape) {
    const auto* files = packs.resources("worldgen/configured_carver");
    if (!files) unsupported("missing configured carvers");
    const auto it = files->find(name);
    if (it == files->end() || it->second.size() > 65536) unsupported(name);
    const auto root = Json::parse(it->second);
    if (!root || root->kind() != Kind::object || root->members().size() != 2) unsupported(name);
    const auto& type = text(*root, "type");
    Config c;
    if (type == "minecraft:cave") c.kind = Config::Kind::cave;
    else if (type == "minecraft:nether_cave") c.kind = Config::Kind::nether;
    else if (type == "minecraft:canyon") c.kind = Config::Kind::canyon;
    else unsupported("carver type");
    const auto& config = field(*root, "config");
    const auto* debug = config.find("debug_settings");
    if (debug) {
        // Alternative visualization states have no effect in normal mode.
        field(config, "debug_settings");
        if (debug->kind() != Kind::object) unsupported("carver debug settings");
        for (const auto& [key, state] : debug->members()) {
            if (key == "debug_mode") flag(*debug, key, false);
            else if (key == "air_state" || key == "water_state" || key == "lava_state" || key == "barrier_state") {
                if (!gameplay::registry::find_block(bundle.schema.content_release, text(field(*debug, key), "Name")))
                    unsupported("carver visualization material");
            } else unsupported("carver visualization setting");
        }
    }
    const auto expected = c.kind == Config::Kind::canyon ? 7u : 8u;
    if (config.kind() != Kind::object || config.members().size() != expected + (debug ? 1u : 0u))
        unsupported("carver fields");
    c.target = replaceable(bundle, packs, materials, field(config, "replaceable"));
    c.chance = static_cast<float>(number(config, "probability", 0., 1.));
    c.origin = height(field(config, "y"), shape);
    c.stretch = scalar(config, "yScale");
    c.lava = anchor(field(config, "lava_level"), shape);
    if (c.kind == Config::Kind::canyon) {
        c.tilt = scalar(config, "vertical_rotation", -16., 16.);
        const auto& form = object(config, "shape", 6);
        c.thickness = scalar(form, "thickness", 0., 32.);
        c.distance = scalar(form, "distance_factor", 0., 4.);
        c.horizontal = scalar(form, "horizontal_radius_factor");
        c.smooth = integer(form, "width_smoothness", 1, 65536);
        c.base = static_cast<float>(number(form, "vertical_radius_default_factor", 0., 32.));
        c.center = static_cast<float>(number(form, "vertical_radius_center_factor", -32., 32.));
    } else {
        c.horizontal = scalar(config, "horizontal_radius_multiplier");
        c.vertical = scalar(config, "vertical_radius_multiplier");
        c.floor = scalar(config, "floor_level", -1., 1.);
    }
    return c;
}
} // namespace

std::vector<std::string> references(const auth::Json& entries) {
    std::vector<std::string> ids;
    const auto add = [&](const Json& value) {
        if (value.kind() != Kind::string || value.as_string().size() > 256 ||
            !protocol::valid_identifier(value.as_string())) unsupported("carver identifier");
        ids.push_back(value.as_string());
    };
    if (entries.kind() == Kind::string) add(entries);
    else if (entries.kind() == Kind::array && entries.items().size() <= 16)
        for (const auto& v : entries.items()) add(v);
    else unsupported("biome carvers");
    return ids;
}

Program compile(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
                const FeatureSchedule& schedule, std::uint64_t seed, contracts::WorldShape shape, int sea, bool lava,
                gameplay::BiomeField::Handle biomes, const std::optional<Aquifer>& aquifer,
                std::vector<std::string>& materials) {
    Program program;
    if (std::ranges::all_of(schedule, [](const auto& list) { return list.empty(); })) return program;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || schedule.size() > 256 ||
        (biomes ? biomes->palette().size() != schedule.size() : schedule.size() != 1))
        unsupported("carver biome program");
    program.seed = seed;
    program.shape = shape;
    program.sea = sea;
    program.lava_sea = lava;
    program.aquifer = aquifer;
    program.dirt = index(materials, "minecraft:dirt");
    program.grass = index(materials, "minecraft:grass_block");
    program.mycelium = index(materials, "minecraft:mycelium");
    const auto require = [&](std::string_view name) {
        if (auto id = index(materials, name)) return id;
        if (materials.size() >= 255) unsupported("carver material palette");
        materials.emplace_back(name);
        return static_cast<std::uint8_t>(materials.size());
    };
    program.lava = require("minecraft:lava");
    if (aquifer || (!lava && sea > shape.min_y)) program.water = require("minecraft:water");
    std::unordered_map<std::string, std::size_t> ids;
    for (const auto& list : schedule) {
        auto& sequence = program.sequences.emplace_back();
        for (const auto& id : list) {
            const auto [it, fresh] = ids.try_emplace(id, ids.size());
            if (fresh) {
                if (ids.size() > 128) unsupported("too many configured carvers");
                auto c = definition(bundle, packs, id, materials, shape);
                if (c.kind == Config::Kind::nether) program.cave_air = require("minecraft:cave_air");
                program.definitions.push_back(c);
            }
            sequence.push_back(it->second);
        }
    }
    if (std::ranges::all_of(program.sequences, [&](const auto& list) { return list == program.sequences.front(); }))
        program.sequences.resize(1);
    else program.biomes = std::move(biomes);
    return program;
}

} // namespace circuit::server::carving
