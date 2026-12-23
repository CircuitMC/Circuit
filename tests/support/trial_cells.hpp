// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "trial_layout.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::test::trial_sample {
inline data::DataPacks resources(const DensityPack& pack, const contracts::VersionBundle& bundle) {
    return data::DataPacks::load(bundle, {{}, {pack.root}}, [&](std::string_view registry, std::string_view name)
            -> std::optional<bool> {
        if (registry != "block") return {};
        return name.empty() || gameplay::registry::find_block(bundle.schema.content_release,name).has_value();
    }).value();
}

inline void lamps(DensityPack& pack, const contracts::VersionBundle& bundle, bool protected_stone = false) {
    configure(pack,false,3);
    pool(pack,"sample","sample",true);
    pack.files[operator_rules] = R"({"processors":[{"processor_type":"minecraft:rule","rules":[
        {"input_predicate":{"predicate_type":"minecraft:random_block_match","block":"minecraft:waxed_copper_bulb","probability":0.17},
         "location_predicate":{"predicate_type":"minecraft:always_true"},
         "output_state":{"Name":"minecraft:waxed_weathered_copper_bulb","Properties":{"lit":"true","powered":"false"}}},
        {"input_predicate":{"predicate_type":"minecraft:random_block_match","block":"minecraft:waxed_copper_bulb","probability":0.39},
         "location_predicate":{"predicate_type":"minecraft:always_true"},
         "output_state":{"Name":"minecraft:waxed_exposed_copper_bulb","Properties":{"lit":"true","powered":"false"}}},
        {"input_predicate":{"predicate_type":"minecraft:random_block_match","block":"minecraft:waxed_copper_bulb","probability":0.49},
         "location_predicate":{"predicate_type":"minecraft:always_true"},
         "output_state":{"Name":"minecraft:waxed_oxidized_copper_bulb","Properties":{"lit":"true","powered":"false"}}}
    ]},{"processor_type":"minecraft:protected_blocks","value":"#lab:preserve"}]})";
    pack.files[gate] = R"({"values":["#lab:substrate"]})";
    pack.files["data/lab/tags/block/substrate.json"] = protected_stone
        ? R"({"values":["minecraft:stone"]})" : R"({"values":["minecraft:obsidian"]})";
    pack.save();
    Pattern part;
    for (int z=1; z<=8; ++z) for (int x=1; x<=8; ++x)
        part.add({x,1,z},"waxed_copper_bulb",{{"lit","true"},{"powered","false"}});
    auto cage = Tag::compound();
    cage.set("id",Tag::string("minecraft:trial_spawner"));
    cage.set("normal_config",Tag::string("minecraft:trial_chamber/breeze/normal"));
    cage.set("ominous_config",Tag::string("minecraft:trial_chamber/breeze/ominous"));
    part.add({5,2,5},"trial_spawner",{{"ominous","false"},{"trial_spawner_state","waiting_for_players"}},std::move(cage));
    chest(part,{5,3,5});
    auto vault = Tag::compound();
    vault.set("id",Tag::string("minecraft:vault"));
    part.add({5,4,5},"vault",{{"facing","north"},{"ominous","false"},{"vault_state","inactive"}},std::move(vault));
    chest(part,{5,5,5});
    for (int i : {0,1}) {
        auto bed = Tag::compound();
        bed.set("id",Tag::string("minecraft:bed"));
        part.add({5+i,6,5},"red_bed",{{"facing","east"},{"part",i ? "head":"foot"},{"occupied","false"}},std::move(bed));
    }
    chest(part,{5,7,5});
    part.save(pack,bundle,"sample",{9,9,9});
}

inline void containers(DensityPack& pack, const contracts::VersionBundle& bundle) {
    configure(pack,false,6);
    pool(pack,"sample","sample");
    pack.save();
    Pattern part;
    auto barrel = Tag::compound();
    barrel.set("id",Tag::string("minecraft:barrel"));
    barrel.set("Items",Tag::list(TagType::end));
    part.add({5,1,5},"barrel",{{"facing","up"},{"open","false"}},std::move(barrel));
    chest(part,{5,2,5});
    part.add({5,3,5},"decorated_pot",{{"facing","west"},{"waterlogged","false"},{"cracked","false"}},
             table("decorated_pot","minecraft:pots/trial_chambers/corridor"));
    auto hopper = Tag::compound();
    hopper.set("id",Tag::string("minecraft:hopper"));
    hopper.set("TransferCooldown",Tag::int_(0));
    hopper.set("Items",Tag::list(TagType::end));
    part.add({5,4,5},"hopper",{{"facing","down"},{"enabled","false"}},std::move(hopper));
    part.add({5,5,5},"dispenser",{{"facing","north"},{"triggered","false"}},
             table("dispenser","minecraft:chests/trial_chambers/supply"));
    part.add({5,6,5},"barrel",{{"facing","up"},{"open","false"}},
             table("barrel","minecraft:chests/trial_chambers/reward"));
    chest(part,{5,7,5});
    part.save(pack,bundle,"sample",{9,9,9});
}
} // namespace circuit::test::trial_sample
