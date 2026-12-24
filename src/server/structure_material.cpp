// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_material.hpp"
#include <charconv>
#include "structure_json.hpp"
#include "structure_resource.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using template_nbt::Tag;
using template_nbt::TagType;
using structure_json::bad;
using gameplay::BlockState;
namespace registry = gameplay::registry;
constexpr std::array<std::string_view,6> faces{"east","south","west","north","up","down"};

std::string_view property(const Tag& owner, std::string_view key) {
    const auto* field = owner.find(key);
    if (!field || field->type() != TagType::string) bad("missing trial block property");
    return field->text();
}

unsigned direction(std::string_view name) {
    for (unsigned i = 0; i < faces.size(); ++i) if (faces[i] == name) return i;
    bad("invalid jigsaw direction");
}

std::string_view rotated(std::string_view name, unsigned turn) {
    for (unsigned i = 0; i < 4; ++i) if (faces[i] == name) return faces[(i+turn)%4];
    return name;
}

std::string_view turn_track(std::string_view value,unsigned r) {
    if (value=="north_south" || value=="east_west")
        return ((value=="north_south")!=(r&1)) ? "north_south" : "east_west";
    constexpr std::string_view corners[]{"north_east","south_east","south_west","north_west"};
    constexpr std::string_view slopes[]{"ascending_north","ascending_east","ascending_south","ascending_west"};
    for (unsigned i=0;i<4;++i) {
        if (value==corners[i]) return corners[(i+r)&3];
        if (value==slopes[i]) return slopes[(i+r)&3];
    }
    bad("unknown rail profile");
}

bool allowed(std::string_view name) {
    // The properties below rotate by cardinal direction or axis. Keep
    // rail shapes, wall signs and other directional encodings separate.
    constexpr std::string_view simple[]{
        "air","barrel","bone_block","cactus","candle","chain","chest","chiseled_sandstone",
        "chiseled_tuff","chiseled_tuff_bricks","cobbled_deepslate","cobblestone","cobweb","copper_block",
        "crafting_table","dead_bush","decorated_pot","diamond_block","dirt","dispenser","flower_pot",
        "glass","gold_block","hopper","iron_block","ladder","magma_block","mangrove_roots","moss_block",
        "moss_carpet","mossy_cobblestone","mud","muddy_mangrove_roots","obsidian","oxidized_cut_copper",
        "packed_ice","podzol","pointed_dripstone","polished_andesite","polished_tuff","potted_dead_bush",
        "powder_snow","red_mushroom","redstone_block","redstone_wire","sand","stone","stone_bricks",
        "trial_spawner","tripwire","tripwire_hook","tuff_bricks","vault","vine","water",
        "waxed_chiseled_copper","waxed_copper_block","waxed_copper_grate","waxed_cut_copper",
        "waxed_oxidized_chiseled_copper","waxed_oxidized_copper","waxed_oxidized_copper_grate",
        "waxed_oxidized_cut_copper",
        "blast_furnace","bricks","campfire","cartography_table","cauldron","coal_block","coarse_dirt",
        "composter","cracked_stone_bricks","damaged_anvil","furnace","gravel","grindstone","iron_bars",
        "loom","mud_bricks","packed_mud","smithing_table","suspicious_gravel","suspicious_sand"};
    constexpr std::string_view suffixes[]{"_bed","_button","_candle","_concrete","_copper_bulb","_door","_fence",
        "_terracotta","_wall","_leaves","_log","_planks","_pressure_plate","_slab","_stained_glass",
        "_stairs","_trapdoor","_wood","_wool"};
    return std::ranges::find(simple,name) != std::end(simple) ||
           std::ranges::any_of(suffixes,[&](auto suffix) { return name.ends_with(suffix); });
}

Material resolve(const VersionBundle& bundle, std::string_view id, std::vector<registry::Property> values,
                 bool complete, bool settlement = false) {
    if (!id.starts_with("minecraft:") || (!settlement && !allowed(id.substr(10))))
        bad("unsupported spatial jigsaw material");
    const auto block = registry::find_block(bundle.schema.content_release,id);
    if (!block) bad("trial material is absent in this release");
    const auto initial = registry::block(*block).default_state;
    const auto count = registry::properties(initial).size();
    if (values.size() > count || (complete && values.size() != count)) bad("invalid trial property count");
    for (std::size_t i = 0; i < values.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            if (values[i].first == values[j].first) bad("duplicate trial block property");
    Material result;
    result.object = registry::block_entity_type(initial);
    if (!complete && !result.object.empty() && !(settlement && result.object == "campfire"))
        bad("a jigsaw final state cannot introduce this block entity");
    if (settlement) {
        // Complete each state before rotation, including the defaults of
        // an asymmetric block named by a connector or replacement rule.
        constexpr std::string_view handled[]{"age","attachment","axis","distance","east","face","facing",
            "half","hanging","has_book","has_bottle_0","has_bottle_1","has_bottle_2","hinge","in_wall",
            "layers","level","lit","moisture","north","occupied","open","part","persistent","pickles",
            "powered","shape","signal_fire","snowy","south","stage","type","up","waterlogged","west",
            "candles","delay","extended","instrument","locked","mode","note","power","rotation",
            "sculk_sensor_phase","short","unstable"};
        for (const auto& item : registry::properties(initial)) {
            const auto& key = item.first;
            if (std::ranges::find(handled, key) == std::end(handled) ||
                (key == "shape" && !id.ends_with("_stairs") && id!="minecraft:rail"))
                bad("unsupported settlement property " + key);
            if (std::ranges::none_of(values, [&](const auto& pair) { return pair.first == key; }))
                values.push_back(item);
        }
        if (values.size() != count) bad("unknown settlement property");
    }
    for (unsigned n = 0; n < 4; ++n) {
        std::vector<registry::Property> turned;
        for (const auto& [key,original] : values) {
            std::string_view value = original;
            if (key == "axis" && (n&1) && (value == "x" || value == "z")) value = value == "x" ? "z" : "x";
            if (key == "rotation") {
                unsigned angle{};
                const auto end = original.data()+original.size();
                auto parsed = std::from_chars(original.data(),end,angle);
                if (parsed.ec != std::errc{} || parsed.ptr != end || angle >= 16) bad("invalid template rotation");
                turned.emplace_back(key,std::to_string((angle+4*n)%16));
                continue;
            }
            if (key == "facing") value = rotated(value,n);
            if (key == "shape" && id=="minecraft:rail") value=turn_track(value,n);
            turned.emplace_back(rotated(key,n),value);
        }
        const auto raw = registry::state_of(*block,turned);
        if (!raw) bad("unregistered trial block state");
        const auto state = gameplay::physics::modeled_state_of(*raw).value_or(BlockState::registered(*raw));
        if (gameplay::physics::registry_state_of(state) != raw || registry::block_entity_type(*raw) != result.object)
            bad("unrepresentable trial state");
        result.states[n] = state.raw();
    }
    return result;
}
} // namespace

static Material palette_cell(const VersionBundle& bundle, const Tag& value, bool settlement, bool complete) {
    if (!template_nbt::fields(value,{"Name","Properties"})) bad("unsupported trial palette field");
    const auto name = property(value,"Name");
    const auto* attr = value.find("Properties");
    if (attr && attr->type() != TagType::compound) bad("invalid trial properties");
    Material result;
    if (name == "minecraft:jigsaw") {
        if (!attr || !template_nbt::fields(*attr,{"orientation"})) bad("invalid jigsaw orientation");
        const auto text = property(*attr,"orientation");
        const auto split = text.find('_');
        if (split == text.npos) bad("incomplete jigsaw orientation");
        result.front = direction(text.substr(0,split));
        result.top = direction(text.substr(split+1));
        if (result.front < 4 ? result.top != 4 : result.top >= 4) bad("non-orthogonal jigsaw orientation");
        result.type = Material::Type::connector;
    } else if (name == "minecraft:structure_block") {
        if (!attr || !template_nbt::fields(*attr,{"mode"}) || property(*attr,"mode") != "save")
            bad("unsupported structure marker mode");
        result.type = Material::Type::save_marker;
    } else if (!settlement && name == "minecraft:structure_void") {
        if (attr && !attr->keys().empty()) bad("invalid structure void");
        result.type = Material::Type::skip;
    } else {
        std::vector<registry::Property> values;
        if (attr) for (const auto& key : attr->keys()) values.emplace_back(key,property(*attr,key));
        result = resolve(bundle,name,std::move(values),complete,settlement);
    }
    return result;
}

Material trial_material(const VersionBundle& bundle, const Tag& value) {
    return palette_cell(bundle, value, false, true);
}

Material settlement_material(const VersionBundle& bundle, const Tag& value, bool complete) {
    return palette_cell(bundle, value, true, complete);
}

static Material resolve_socket(const VersionBundle& bundle, std::string_view value, bool settlement) {
    if (value.empty() || value.size() > 1024 || value.ends_with(",]")) bad("invalid jigsaw final state");
    auto parsed = protocol::parse_notation(value);
    if (!parsed) bad("malformed jigsaw final state");
    if (parsed->first == "minecraft:structure_void" && parsed->second.empty()) {
        Material result;
        result.type = Material::Type::skip;
        return result;
    }
    return resolve(bundle,parsed->first,std::move(parsed->second),false,settlement);
}

Material final_material(const VersionBundle& bundle, std::string_view value) {
    return resolve_socket(bundle, value, false);
}

Material settlement_final(const VersionBundle& bundle, std::string_view value) {
    // Both surveyed releases retain a fence at a village socket with
    // one extra closing bracket. Keep strict notation for command input.
    if (value.size() <= 1024 && value.ends_with("]]")) value.remove_suffix(1);
    return resolve_socket(bundle, value, true);
}
} // namespace circuit::server::jigsaw
