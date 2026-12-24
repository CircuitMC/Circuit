// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_hut.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <map>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using gameplay::BlockState;
using gameplay::BiomePopulation;
using gameplay::EntityKind;
namespace registry = gameplay::registry;

void override_pool(Hut& hut, const Json& value, std::string_view group) {
    fields(value, {"bounding_box", "spawns"});
    const auto& list = field(value, "spawns");
    if (text(field(value, "bounding_box")) != "piece" || list.kind() != Kind::array ||
        list.items().size() != 1) bad("unsupported hut population");
    const auto& rule = list.items().front();
    fields(rule, {"type", "minCount", "maxCount", "weight"});
    const bool witch = group == "monster";
    const auto category = witch ? BiomePopulation::Category::monster : BiomePopulation::Category::creature;
    auto& pool = hut.overrides.pools[static_cast<std::size_t>(category)];
    const auto key = id(text(field(rule, "type")));
    if (key != (witch ? "minecraft:witch" : "minecraft:cat")) bad("unsupported hut resident");
    pool.total = integer(field(rule, "weight"), 1, 1);
    pool.groups.push_back({key, witch ? EntityKind::witch : EntityKind::cat, pool.total,
                           integer(field(rule,"minCount"), 1, 1), integer(field(rule,"maxCount"), 1, 1)});
}

BlockState state(const VersionBundle& version, std::string_view label) {
    const auto key = registry::find_block(version.schema.content_release, label);
    if (!key) bad("unsupported hut material");
    const auto raw = registry::block(*key).default_state;
    return gameplay::physics::modeled_state_of(raw).value_or(BlockState::registered(raw));
}

// Original raised cabin with a glazed strip, a walk-through porch and a
// two-step inset roof. No template data is embedded in the server.
void cabin(const VersionBundle& version, Hut& out) {
    const auto floor = state(version, "minecraft:birch_planks");
    const auto rim = state(version, "minecraft:dark_oak_planks");
    const auto roof = state(version, "minecraft:green_terracotta");
    const auto post = state(version, "minecraft:oak_log");
    const auto pane = state(version, "minecraft:lime_stained_glass");
    for (int z = 0; z < 9; ++z) for (int x = 0; x < 7; ++x) {
        const bool corner = (x == 0 || x == 6) && (z == 0 || z == 8);
        const bool beam = (x == 1 || x == 5) && (z == 2 || z == 7);
        for (int y = 0; y < 7; ++y) {
            BlockState value;
            if (y == 0) {
                if (!beam) continue;
                value = post;
            } else if (y == 1) {
                if (corner) continue;
                value = x == 0 || x == 6 || z == 0 || z == 8 ? rim : floor;
            } else if (y == 5) {
                if (corner || z == 0) continue;
                value = roof;
            } else if (y == 6) {
                if (!x || x == 6 || z < 2 || z == 8) continue;
                value = x == 1 || x == 5 || z == 2 || z == 7 ? rim : roof;
            } else if (beam) value = post;
            else if ((x == 1 || x == 5) && z > 2 && z < 7)
                value = y == 3 ? pane : rim;
            else if (x > 1 && x < 5 && z == 7) value = y == 3 ? pane : rim;
            else if (x > 1 && x < 5 && z == 2 && (x == 4 || y == 4)) value = rim;
            out.tiles[0].push_back({{x,y,8-z},value});
            out.tiles[1].push_back({{z,y,x},value});
            out.tiles[2].push_back({{x,y,z},value});
            out.tiles[3].push_back({{8-z,y,x},value});
        }
    }
}

void supplied(const VersionBundle& version, std::string_view bytes, Hut& out) {
    const auto plan = prepare_template(version, bytes);
    if (!plan || plan->size != BlockPos{7,7,9}) bad("invalid hut template or extent");
    // Normalize mirrors about the template pivot. The saved O field is
    // the piece orientation, which includes reflection for two headings.
    for (unsigned i = 0; i < 4; ++i) {
        const auto mirror = i < 2 ? TemplateMirror::left_right : TemplateMirror::none;
        const auto turn = i & 1 ? TemplateRotation::clockwise_90 : TemplateRotation::none;
        const BlockPos offset{i == 3 ? 8 : 0, 0, i == 0 ? 8 : 0};
        const auto writes = plan->place(version, DimensionId::overworld, offset, turn, mirror);
        if (!writes) bad("invalid hut template transform");
        bool support{}, feet{}, head{};
        const int x = i == 1 ? 3 : i == 3 ? 5 : 2;
        const int z = i == 0 ? 5 : i == 2 ? 3 : 2;
        for (const auto& cell : *writes) {
            const auto value = BlockState::decode(cell.state);
            if (!value || cell.pos.y < 0 || cell.pos.y >= 7 || cell.pos.x < 0 || cell.pos.x >= (i&1 ? 9 : 7) ||
                cell.pos.z < 0 || cell.pos.z >= (i&1 ? 7 : 9)) bad("hut cell outside the piece");
            if (cell.pos.x == x && cell.pos.z == z) {
                if (cell.pos.y == 1)
                    support = !gameplay::physics::collision_boxes(*value, version.schema.content_release).empty();
                if (cell.pos.y == 2) feet = value->is_air();
                if (cell.pos.y == 3) head = value->is_air();
            }
            out.tiles[i].push_back({cell.pos, *value});
        }
        if (!support || !feet || !head) bad("hut requires a floor and two explicit air cells for residents");
    }
}
} // namespace

Root hut_settings(const VersionBundle& version, const data::DataPacks& packs,
                  const StructureRegistry::Definition& definition, const std::string& name,
                  unsigned ordinal, std::size_t& cells) {
    fields(definition.body, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation"});
    if (definition.step != "surface_structures" || definition.adaptation != "none")
        bad("unsupported hut placement");
    auto hut = std::make_shared<Hut>();
    const auto& overrides = field(definition.body, "spawn_overrides");
    fields(overrides, {"creature", "monster"});
    for (const auto& [key, value] : overrides.members()) override_pool(*hut,value,key);
    const auto* tagged = packs.tag("worldgen/structure", "minecraft:cats_spawn_as_black");
    hut->black_cats = tagged && std::ranges::find(*tagged, name) != tagged->end();
    const auto* templates = packs.resources("structure");
    if (templates && templates->contains(name)) supplied(version, templates->at(name), *hut);
    else cabin(version, *hut);
    for (const auto& tiles : hut->tiles) {
        if (tiles.size() > cells) bad("excessive hut templates");
        cells -= tiles.size();
    }
    auto pool = std::make_shared<Pool>();
    pool->entries.push_back({name, {}, 1, false, false, {}, false, {}, std::move(hut)});
    pool->total = 1;
    Root result{};
    result.pool = std::move(pool);
    result.depth = 1;
    result.hut = ordinal;
    return result;
}
} // namespace circuit::server::jigsaw
