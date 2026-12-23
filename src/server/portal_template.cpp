// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_portal.hpp"
#include "structure_json.hpp"
#include "structure_material.hpp"
#include "structure_resource.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace structure_json;
using template_nbt::Tag;
using template_nbt::TagType;
using gameplay::BlockState;
namespace registry = gameplay::registry;

std::string_view prop(const Tag& parent, std::string_view field) {
    const auto* value = parent.find(field);
    if (!value || value->type() != TagType::string) bad("missing portal " + std::string(field));
    return value->text();
}

std::string_view turn(std::string_view dir, unsigned orientation) {
    constexpr std::array<std::string_view,4> faces{"east","south","west","north"};
    for (unsigned n = 0; n < 4; ++n) if (dir == faces[n]) {
        const auto mirrored = orientation >= 4 && n % 2 == 0;
        return faces[(n + orientation + (mirrored ? 2 : 0)) % 4];
    }
    return dir;
}

PortalPattern::Paint color(const VersionBundle& version, std::string_view id, const Tag* properties) {
    constexpr std::string_view allowed[]{
        "air","chest","chiseled_stone_bricks","cracked_stone_bricks","crying_obsidian",
        "gold_block","iron_bars","iron_block","lava","magma_block","mossy_stone_bricks","netherrack",
        "obsidian","smooth_stone_slab","stone","stone_brick_slab","stone_brick_stairs","stone_brick_wall",
        "stone_bricks","stone_slab"};
    if (!id.starts_with("minecraft:") || std::ranges::find(allowed,id.substr(10)) == std::end(allowed))
        bad("unsupported portal material " + std::string(id));
    const auto block = registry::find_block(version.schema.content_release,id);
    if (!block) bad("missing portal material");
    const auto count = registry::properties(registry::block(*block).default_state).size();
    if ((properties && properties->type() != TagType::compound) ||
        (properties ? properties->keys().size() : 0) != count) bad("invalid portal property count");
    PortalPattern::Paint paint;
    paint.chest = id == "minecraft:chest";
    if (paint.chest && (!properties || prop(*properties,"type") != "single"))
        bad("only single portal chests are supported");
    for (unsigned i = 0; i < paint.states.size(); ++i) {
        std::vector<registry::Property> transformed;
        if (properties) for (const auto& key : properties->keys()) {
            auto value = prop(*properties,key);
            if (key == "facing") value = turn(value,i);
            if (key == "shape" && i >= 4) {
                if (value == "inner_left") value = "inner_right";
                else if (value == "inner_right") value = "inner_left";
                else if (value == "outer_left") value = "outer_right";
                else if (value == "outer_right") value = "outer_left";
            }
            transformed.emplace_back(turn(key,i),value);
        }
        const auto raw = registry::state_of(*block,transformed);
        if (!raw) bad("invalid portal block property");
        auto& state = paint.states[i];
        state = gameplay::physics::modeled_state_of(*raw).value_or(BlockState::registered(*raw));
        if (gameplay::physics::registry_state_of(state) != raw ||
            (paint.chest ? state.type() != gameplay::BlockType::chest : !registry::block_entity_type(*raw).empty()))
            bad("unrepresentable portal block");
    }
    return paint;
}

PortalPattern pattern(const VersionBundle& version, const Tag& source) {
    using namespace template_nbt;
    if (!template_nbt::fields(source,{"DataVersion","size","entities","blocks","palette","author"}))
        bad("unsupported portal template fields");
    const auto* data = source.find("DataVersion");
    const auto size = coordinates(source.find("size"));
    const auto* blocks = source.find("blocks");
    const auto* palette = source.find("palette");
    const auto* entities = source.find("entities");
    if (!data || data->type() != TagType::int_ || data->integer() != version.data_version ||
        !size || size->x < 1 || size->x > 16 || size->y < 1 || size->y > 48 || size->z < 1 || size->z > 16 ||
        !list_of(blocks,TagType::compound) || blocks->items().empty() || blocks->items().size() > 12288 ||
        !list_of(palette,TagType::compound) || palette->items().empty() || palette->items().size() > 256 ||
        (entities && (!list_of(entities,TagType::compound) || !entities->items().empty())))
        bad("invalid portal template");
    PortalPattern result;
    result.size = *size;
    std::set<unsigned> sockets;
    for (const auto& entry : palette->items()) {
        if (!template_nbt::fields(entry,{"Name","Properties"})) bad("extra portal palette fields");
        const auto id = prop(entry,"Name");
        if (id == "minecraft:jigsaw") {
            (void)trial_material(version,entry);
            sockets.insert(static_cast<unsigned>(result.materials.size()));
            result.materials.emplace_back();
        } else result.materials.push_back(color(version,id,entry.find("Properties")));
    }
    std::set<BlockPos> seen;
    std::map<std::string_view,unsigned> finals;
    for (const auto& value : blocks->items()) {
        const auto p = coordinates(value.find("pos"));
        const auto* index = value.find("state");
        if (!template_nbt::fields(value,{"pos","state","nbt"}) || !p || !inside(*p,*size) ||
            !seen.emplace(*p).second || !index || index->type() != TagType::int_ || index->integer() < 0 ||
            std::cmp_greater_equal(index->integer(),palette->items().size())) bad("invalid portal cell");
        auto slot = static_cast<unsigned>(index->integer());
        const auto* object = value.find("nbt");
        const bool socket = sockets.contains(slot);
        if (socket) {
            if (!object || !template_nbt::fields(*object,{"id","joint","name","target","pool","final_state"}) ||
                prop(*object,"id") != "minecraft:jigsaw") bad("invalid portal final state");
            for (const auto k : {"joint","name","target","pool"}) if (object->find(k)) (void)prop(*object,k);
            const auto final = prop(*object,"final_state");
            if (final != "minecraft:netherrack" && final != "minecraft:air")
                bad("unsupported portal final material");
            auto [it,inserted] = finals.try_emplace(final,static_cast<unsigned>(result.materials.size()));
            if (inserted) result.materials.push_back(color(version,final,nullptr));
            slot = it->second;
        } else if (result.materials.at(slot).chest) {
            if (!object || !template_nbt::fields(*object,{"id","LootTable"}) ||
                prop(*object,"id") != "minecraft:chest" ||
                prop(*object,"LootTable") != "minecraft:chests/ruined_portal")
                bad("invalid portal chest table");
        } else if (object) bad("unexpected portal object");
        result.cells.push_back({*p,slot,socket});
    }
    return result;
}

PortalSetup setup(const Json& value) {
    fields(value,{"placement","air_pocket_probability","can_be_cold","mossiness","overgrown",
                  "replace_with_blackstone","vines","weight"});
    auto flag = [&](std::string_view key) {
        const auto& v = field(value,key);
        if (v.kind() != Kind::boolean) bad("invalid portal flag");
        return v.as_bool();
    };
    auto fraction = [&](std::string_view key) {
        const auto& v = field(value,key);
        if (v.kind() != Kind::number || !std::isfinite(v.as_number()) || v.as_number() < 0 || v.as_number() > 1)
            bad("invalid portal probability");
        return static_cast<float>(v.as_number());
    };
    const auto& weight = field(value,"weight");
    if (weight.kind() != Kind::number || !std::isfinite(weight.as_number()) ||
        weight.as_number() <= 0 || weight.as_number() > std::numeric_limits<float>::max() ||
        !static_cast<float>(weight.as_number())) bad("invalid portal weight");
    const auto& mode = text(field(value,"placement"));
    for (int i = 0; i < 6; ++i) {
        const auto placement = static_cast<PortalPlacement>(i);
        if (mode == portal_mode(placement))
            return {placement,fraction("air_pocket_probability"),fraction("mossiness"),
                    static_cast<float>(weight.as_number()),flag("can_be_cold"),flag("vines"),
                    flag("overgrown"),flag("replace_with_blackstone")};
    }
    bad("unknown portal placement");
}
} // namespace

Root portal_settings(const VersionBundle& version, const data::DataPacks& packs,
    const StructureRegistry::Definition& def, unsigned ordinal, WorldShape shape,
    std::size_t& remaining, PortalLibrary& library) {
    fields(def.body,{"type","step","biomes","spawn_overrides","terrain_adaptation","setups"});
    if (def.type != "minecraft:ruined_portal" || def.step != "surface_structures" || def.adaptation != "none" ||
        !field(def.body,"spawn_overrides").members().empty()) bad("unsupported portal placement");
    const auto& rows = field(def.body,"setups");
    if (rows.kind() != Kind::array || rows.items().empty() || rows.items().size() > 64)
        bad("invalid number of portal setups");
    auto settings = std::make_shared<PortalSettings>();
    settings->shape = shape;
    for (const auto& row : rows.items()) {
        settings->choices.push_back(setup(row));
        settings->weight += settings->choices.back().weight;
        if (!std::isfinite(settings->weight)) bad("excessive portal weights");
    }
    auto pool = std::make_shared<Pool>();
    for (unsigned n = 0; n < 13; ++n) {
        const auto name = std::string("minecraft:ruined_portal/") +
            (n < 10 ? "portal_" : "giant_portal_") + std::to_string(n % 10 + 1);
        if (!library.contains(name)) {
            auto source = template_nbt::load(version,packs,name,template_nbt::read_root);
            if (!source) bad("portal template " + name + " " + source.error());
            auto object = std::make_shared<PortalPattern>(pattern(version,*source));
            if (object->cells.size() > remaining) bad("portal cell budget exhausted");
            remaining -= object->cells.size();
            library.emplace(name,std::move(object));
        }
        auto& entry = pool->entries.emplace_back();
        entry.location = name;
        entry.weight = 1;
        entry.portal = library.at(name);
        ++pool->total;
    }
    Root root;
    root.portal = std::move(settings);
    root.portal_ordinal = ordinal;
    root.depth = 1;
    root.pool = std::move(pool);
    return root;
}
} // namespace circuit::server::jigsaw
