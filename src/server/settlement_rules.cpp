// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_data.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace structure_json;
using protocol::nbt::Tag;
using Match = SettlementRules::Match;
using Form = Match::Form;
using contracts::VersionBundle;
namespace registry = gameplay::registry;

float chance(const Json& value) {
    if (value.kind() != Kind::number || !std::isfinite(value.as_number()) ||
        value.as_number() < 0 || value.as_number() > 1) bad("invalid settlement rule probability");
    return static_cast<float>(value.as_number());
}

Material state(const VersionBundle& bundle, const Json& data) {
    fields(data, {"Name","Properties"});
    auto tag = Tag::compound();
    tag.set("Name",Tag::string(id(text(field(data,"Name")))));
    if (const auto* attributes = data.find("Properties")) {
        fields(*attributes);
        auto& values = tag.set("Properties",Tag::compound());
        for (const auto& [key,value] : attributes->members()) values.set(key,Tag::string(text(value)));
    }
    auto material = settlement_material(bundle,tag,false);
    if (material.type != Material::Type::block) bad("rule cannot introduce marker blocks");
    return material;
}

Match block_tag(const VersionBundle& bundle, const data::DataPacks& packs,
                std::string key, std::size_t& budget, bool prefixed) {
    if (prefixed) {
        if (!key.starts_with('#')) bad("expected settlement block tag");
        key.erase(0,1);
    }
    key = id(key);
    const auto* members = packs.tag("block",key);
    if (!members || members->size() > 4096 || members->size() > budget)
        bad("missing or oversized rule tag " + key);
    budget -= members->size();
    Match result;
    result.form = Form::tag;
    for (const auto& member : *members) {
        if (!registry::find_block(bundle.schema.content_release,member)) bad("unknown settlement tag member");
        result.tag.insert(member);
    }
    return result;
}

Match match(const VersionBundle& bundle, const data::DataPacks& packs, const Json& spec, std::size_t& budget) {
    const auto type = id(text(field(spec,"predicate_type")));
    Match result;
    if (type == "minecraft:always_true") {
        fields(spec, {"predicate_type"});
    } else if (type == "minecraft:tag_match") {
        fields(spec, {"predicate_type","tag"});
        return block_tag(bundle,packs,text(field(spec,"tag")),budget,false);
    } else if (type == "minecraft:blockstate_match") {
        fields(spec, {"predicate_type","block_state"});
        result.form = Form::state;
        result.state = state(bundle,field(spec,"block_state")).states.front();
    } else {
        if (type == "minecraft:random_block_match") {
            fields(spec, {"predicate_type","block","probability"});
            result.form = Form::random_block;
            result.chance = chance(field(spec,"probability"));
        } else if (type == "minecraft:block_match") {
            fields(spec, {"predicate_type","block"});
            result.form = Form::block;
        } else bad("unsupported settlement rule predicate " + type);
        result.block = id(text(field(spec,"block")));
        if (!registry::find_block(bundle.schema.content_release,result.block)) bad("unknown settlement rule block");
    }
    return result;
}

std::optional<SettlementRules::Range> linear(const Json& spec) {
    const auto type = id(text(field(spec,"predicate_type")));
    if (type == "minecraft:always_true") {
        fields(spec, {"predicate_type"});
        return {};
    }
    fields(spec, {"predicate_type","axis","min_dist","max_dist","min_chance","max_chance"});
    if (type != "minecraft:axis_aligned_linear_pos") bad("unsupported positional settlement rule");
    const auto& axis = text(field(spec,"axis"));
    const auto first = integer(field(spec,"min_dist"),0,65535);
    const auto last = integer(field(spec,"max_dist"),1,65535);
    if ((axis != "x" && axis != "y" && axis != "z") || first >= last) bad("invalid linear settlement range");
    return SettlementRules::Range{first,last,chance(field(spec,"min_chance")),chance(field(spec,"max_chance")),axis[0]};
}
} // namespace

std::shared_ptr<const SettlementRules> settlement_rules(const VersionBundle& bundle,
    const data::DataPacks& packs, const std::string& key, std::size_t& bytes) {
    const auto obj = load(packs.resources("worldgen/processor_list"),key,bytes);
    fields(obj,{"processors"});
    const auto& list = field(obj,"processors");
    if (list.kind() != Kind::array || list.items().size() > 16) bad("invalid settlement processor sequence");
    auto result = std::make_shared<SettlementRules>();
    std::size_t tests = 128;
    for (const auto& spec : list.items()) {
        auto& processor = result->sequence.emplace_back();
        const auto type = id(text(field(spec,"processor_type")));
        if (type == "minecraft:block_rot") {
            fields(spec,{"processor_type","integrity","rottable_blocks"});
            processor.integrity = chance(field(spec,"integrity"));
            if (const auto* tag = spec.find("rottable_blocks"))
                processor.rottable = block_tag(bundle,packs,text(*tag),bytes,true);
            continue;
        }
        if (type == "minecraft:protected_blocks") {
            fields(spec,{"processor_type","value"});
            processor.protected_terrain = block_tag(bundle,packs,text(field(spec,"value")),bytes,true);
            continue;
        }
        if (type != "minecraft:rule") bad("unsupported settlement processor " + type);
        fields(spec,{"processor_type","rules"});
        const auto& rules = field(spec,"rules");
        if (rules.kind() != Kind::array || rules.items().size() > tests) bad("invalid settlement rule sequence");
        tests -= rules.items().size();
        for (const auto& rule : rules.items()) {
            fields(rule,{"input_predicate","location_predicate","output_state","position_predicate"});
            auto& entry = processor.tests.emplace_back();
            entry.incoming = match(bundle,packs,field(rule,"input_predicate"),bytes);
            entry.terrain = match(bundle,packs,field(rule,"location_predicate"),bytes);
            entry.output = state(bundle,field(rule,"output_state"));
            if (!entry.output.object.empty() && entry.output.object != "campfire")
                bad("unsupported settlement replacement object");
            if (const auto* test = rule.find("position_predicate")) entry.range = linear(*test);
        }
    }
    return result;
}
} // namespace circuit::server::jigsaw
