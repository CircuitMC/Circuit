// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_trial.hpp"
#include <circuit/contracts/command_storage.hpp>
#include "structure_json.hpp"
#include "structure_material.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace structure_json;
using Trial = TrialSettings;

void direct(Trial::Choice& choice, const Json& directive) {
    fields(directive, {"type", "alias", "target"});
    if (id(text(field(directive, "type"))) != "minecraft:direct" ||
        !choice.targets.emplace(id(text(field(directive, "alias"))), id(text(field(directive, "target")))).second)
        bad("invalid direct pool alias");
}

Trial::Binding binding(const Json& alias, std::size_t& budget) {
    Trial::Binding result;
    const auto type = id(text(field(alias, "type")));
    if (type == "minecraft:direct") {
        if (!budget) bad("too many pool aliases");
        --budget;
        // A direct replacement requires no random draw.
        direct(result.choices.emplace_back(Trial::Choice{1,{}}), alias);
        return result;
    }
    const bool group = type == "minecraft:random_group";
    if (group) fields(alias, {"type", "groups"});
    else if (type == "minecraft:random") fields(alias, {"type", "alias", "targets"});
    else bad("unsupported pool alias type");
    const auto& choices = field(alias, group ? "groups" : "targets");
    if (choices.kind() != Kind::array || choices.items().empty() || choices.items().size() > 256)
        bad("invalid weighted pool alias");
    for (const auto& item : choices.items()) {
        fields(item, {"weight", "data"});
        const auto& data = field(item, "data");
        const auto weight = integer(field(item, "weight"), 1, 65535);
        auto& choice = result.choices.emplace_back(Trial::Choice{weight,{}});
        result.total += weight;
        if (group) {
            if (data.kind() != Kind::array || data.items().empty() || data.items().size() > budget)
                bad("invalid pool alias group");
            budget -= data.items().size();
            for (const auto& directive : data.items()) direct(choice, directive);
            // No branch may conditionally leave an alias unbound.
            const auto& keys = result.choices.front().targets;
            if (keys.size() != choice.targets.size() ||
                std::ranges::any_of(keys, [&](const auto& q) { return !choice.targets.contains(q.first); }))
                bad("inconsistent pool alias domains");
        } else {
            if (!budget) bad("too many pool aliases");
            --budget;
            choice.targets.emplace(id(text(field(alias, "alias"))), id(text(data)));
        }
    }
    return result;
}

int anchor(const Json& value) {
    fields(value, {"absolute"});
    return integer(field(value, "absolute"), -2032, 2031) - 1;
}

void exclusions(Trial& profile, const Json& overrides) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(Trial::Category::count)> names{
        "monster", "creature", "ambient", "axolotls", "underground_water_creature",
        "water_creature", "water_ambient", "misc"};
    fields(overrides);
    for (const auto& [name, obj] : overrides.members()) {
        fields(obj, {"bounding_box", "spawns"});
        const auto it = std::ranges::find(names, name);
        const auto& spawns = field(obj, "spawns");
        if (it == names.end() || text(field(obj, "bounding_box")) != "piece" ||
            spawns.kind() != Kind::array || !spawns.items().empty()) bad("unsupported underground spawn override");
        profile.suppress[it - names.begin()] = true;
    }
}

TrialProcessors::Rule rule(const contracts::VersionBundle& bundle, const Json& obj) {
    using protocol::nbt::Tag;
    fields(obj, {"input_predicate", "location_predicate", "output_state"});
    const auto& input = field(obj, "input_predicate");
    fields(input, {"predicate_type", "probability", "block"});
    const auto& location = field(obj, "location_predicate");
    fields(location, {"predicate_type"});
    if (id(text(field(input, "predicate_type"))) != "minecraft:random_block_match" ||
        id(text(field(location, "predicate_type"))) != "minecraft:always_true")
        bad("unsupported template processor predicate");
    const auto& p = field(input, "probability");
    if (p.kind() != Kind::number || !std::isfinite(p.as_number()) || p.as_number() < 0 || p.as_number() > 1)
        bad("invalid template processor probability");
    const auto name = id(text(field(input, "block")));
    const auto type = gameplay::registry::find_block(bundle.schema.content_release, name);
    if (!type || !gameplay::registry::block_entity_type(gameplay::registry::block(*type).default_state).empty())
        bad("unsupported processor source");
    const auto& output = field(obj, "output_state");
    fields(output, {"Name", "Properties"});
    auto tag = Tag::compound();
    tag.set("Name", Tag::string(id(text(field(output, "Name")))));
    if (const auto* attrs = output.find("Properties")) {
        fields(*attrs);
        auto& properties = tag.set("Properties", Tag::compound());
        for (const auto& [key,value] : attrs->members()) properties.set(key, Tag::string(text(value)));
    }
    const auto material = trial_material(bundle, tag);
    if (material.type != Material::Type::block || !material.object.empty() ||
        !std::ranges::all_of(material.states, [&](auto state) { return state == material.states[0]; }))
        bad("unsupported processor output");
    return {name, static_cast<float>(p.as_number()), material.states[0]};
}
TrialProcessors::Cap archaeology(const contracts::VersionBundle& version, const data::DataPacks& packs,
                                 const Json& item) {
    fields(item, {"processor_type","limit","delegate"});
    TrialProcessors::Cap cap;
    cap.limit = integer(field(item,"limit"),0,4096);
    const auto& delegate = field(item,"delegate");
    fields(delegate, {"processor_type","rules"});
    const auto& rules = field(delegate,"rules");
    if (id(text(field(delegate,"processor_type"))) != "minecraft:rule" ||
        rules.kind() != Kind::array || rules.items().size() != 1) bad("unsupported capped delegate");
    const auto& target = rules.items().front();
    fields(target, {"input_predicate","location_predicate","block_entity_modifier","output_state"});
    const auto& input = field(target,"input_predicate");
    const auto& location = field(target,"location_predicate");
    const auto& modifier = field(target,"block_entity_modifier");
    fields(input, {"predicate_type","tag"});
    fields(location, {"predicate_type"});
    fields(modifier, {"type","loot_table"});
    if (id(text(field(input,"predicate_type"))) != "minecraft:tag_match" ||
        id(text(field(location,"predicate_type"))) != "minecraft:always_true" ||
        id(text(field(modifier,"type"))) != "minecraft:append_loot") bad("unsupported capped rule");
    const auto* tag = packs.tag("block", id(text(field(input,"tag"))));
    if (!tag || tag->size() > 4096) bad("invalid archaeology block tag");
    for (const auto& name : *tag) {
        const auto type = gameplay::registry::find_block(version.schema.content_release,name);
        if (!type || !gameplay::registry::block_entity_type(gameplay::registry::block(*type).default_state).empty())
            bad("unsupported archaeology substrate");
        cap.replaceable.insert(name);
    }
    const auto& state = field(target,"output_state");
    fields(state, {"Name","Properties"});
    const auto name = id(text(field(state,"Name")));
    const auto& properties = field(state,"Properties");
    fields(properties, {"dusted"});
    if ((name != "minecraft:suspicious_gravel" && name != "minecraft:suspicious_sand") ||
        text(field(properties,"dusted")) != "0") bad("expected undisturbed archaeology block");
    using protocol::nbt::Tag;
    auto block = Tag::compound();
    block.set("Name",Tag::string(name));
    block.set("Properties",Tag::compound()).set("dusted",Tag::string("0"));
    cap.output = trial_material(version,block).states.front();
    cap.table = id(text(field(modifier,"loot_table")));
    if (!contracts::valid_storage_id(cap.table)) bad("invalid archaeology table key");
    return cap;
}
} // namespace

Root trial_settings(const StructureRegistry::Definition& definition, contracts::WorldShape shape, unsigned ordinal) {
    const auto& obj = definition.body;
    fields(obj, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation", "start_pool",
                 "size", "start_height", "use_expansion_hack", "max_distance_from_center",
                 "dimension_padding", "pool_aliases", "liquid_settings", "project_start_to_heightmap"});
    const bool buried = definition.adaptation == "bury";
    const auto* projection = obj.find("project_start_to_heightmap");
    const auto* liquids = obj.find("liquid_settings");
    if (buried && (!projection || text(*projection) != "WORLD_SURFACE_WG" ||
                   (liquids && text(*liquids) != "apply_waterlogging")))
        bad("unsupported buried projection or liquid policy");
    const auto& hack = field(obj, "use_expansion_hack");
    if (definition.type != "minecraft:jigsaw" || definition.step != "underground_structures" ||
        hack.kind() != Kind::boolean || hack.as_bool() ||
        (!buried && (projection || definition.adaptation != "encapsulate" || !liquids ||
                     text(*liquids) != "ignore_waterlogging"))) bad("unsupported underground jigsaw");
    Root root{};
    auto trial = std::make_shared<Trial>();
    trial->shape = shape;
    trial->buried = buried;
    root.projected = buried;
    trial->ordinal = ordinal;
    if (const auto* padding = obj.find("dimension_padding")) trial->padding = integer(*padding, 0, shape.height/2);
    root.depth = static_cast<unsigned>(integer(field(obj, "size"), 1, 20));
    root.max_distance = integer(field(obj, "max_distance_from_center"), 1, 116);
    const auto& start = field(obj, "start_height");
    if (start.find("type")) {
        fields(start, {"type", "min_inclusive", "max_inclusive"});
        if (id(text(field(start, "type"))) != "minecraft:uniform") bad("unsupported trial height provider");
        root.height = anchor(field(start, "min_inclusive"));
        trial->high_origin = anchor(field(start, "max_inclusive"));
        if (*trial->high_origin < root.height) bad("reversed trial height range");
    } else root.height = anchor(start);
    if (!root.projected && (root.height < shape.min_y + trial->padding ||
        trial->high_origin.value_or(root.height) >= shape.min_y + shape.height - trial->padding))
        bad("trial height outside dimension padding");
    exclusions(*trial, field(obj, "spawn_overrides"));
    if (const auto* all = obj.find("pool_aliases")) {
        if (all->kind() != Kind::array || all->items().size() > 128) bad("invalid trial aliases");
        std::size_t budget = 4096;
        std::set<std::string> keys;
        for (const auto& value : all->items()) {
            const auto& next = trial->bindings.emplace_back(binding(value, budget));
            for (const auto& [name,target] : next.choices.front().targets)
                if (name == "minecraft:empty" || !keys.insert(name).second) bad("duplicate trial alias");
        }
        for (const auto& entry : trial->bindings) for (const auto& choice : entry.choices)
            for (const auto& [name,target] : choice.targets)
                if (keys.contains(target)) bad("chained trial alias");
    }
    root.trial = std::move(trial);
    return root;
}

std::shared_ptr<const TrialProcessors> trial_processors(const contracts::VersionBundle& bundle,
    const data::DataPacks& packs, const std::string& key, std::size_t& bytes) {
    const auto source = load(packs.resources("worldgen/processor_list"), key, bytes);
    fields(source, {"processors"});
    const auto& list = field(source, "processors");
    if (list.kind() != Kind::array || list.items().size() > 3) bad("unsupported template processor sequence");
    auto result = std::make_shared<TrialProcessors>();
    result->id = key;
    bool protected_blocks{};
    for (const auto& item : list.items()) {
        const auto kind = id(text(field(item, "processor_type")));
        if (protected_blocks) bad("protected blocks must be checked last");
        if (kind == "minecraft:capped") {
            result->caps.push_back(archaeology(bundle,packs,item));
        } else if (!result->caps.empty()) bad("capped rules must finalize the piece");
        else if (kind == "minecraft:rule" && result->rules.empty()) {
            fields(item, {"processor_type", "rules"});
            const auto& rules = field(item, "rules");
            if (rules.kind() != Kind::array || rules.items().empty() || rules.items().size() > 32)
                bad("invalid template rule count");
            for (const auto& value : rules.items()) result->rules.push_back(rule(bundle, value));
        } else if (kind == "minecraft:protected_blocks") {
            fields(item, {"processor_type", "value"});
            const auto& name = text(field(item, "value"));
            if (!name.starts_with('#')) bad("expected protected block tag");
            const auto* tag = packs.tag("block", id(name.substr(1)));
            if (!tag || tag->size() > 4096) bad("missing or excessive protected block tag");
            result->preserved.insert(tag->begin(), tag->end());
            protected_blocks = true;
        } else bad("unsupported template processor");
    }
    return result;
}
} // namespace circuit::server::jigsaw
