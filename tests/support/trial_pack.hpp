// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_pack.hpp"

namespace circuit::test::trial_sample {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using ship_sample::coordinates;

// Deliberately sparse authored cells. No archive is needed for these cases.
struct Pattern {
    Tag states{Tag::list(TagType::compound)};
    Tag cells{Tag::list(TagType::compound)};
    void add(contracts::BlockPos p, std::string id, std::initializer_list<std::pair<std::string,std::string>> props,
             Tag data = {}) {
        auto& cell = cells.push(Tag::compound());
        cell.set("pos",coordinates(p.x,p.y,p.z));
        cell.set("state",Tag::int_(static_cast<int>(states.items().size())));
        if (data.type() != TagType::end) cell.set("nbt",std::move(data));
        auto& state = states.push(Tag::compound());
        state.set("Name",Tag::string("minecraft:"+id));
        if (props.size()) {
            auto& properties = state.set("Properties",Tag::compound());
            for (const auto& [key,value] : props) properties.set(key,Tag::string(value));
        }
    }

    void port(contracts::BlockPos p, std::string orientation, std::string pool, std::string final,
              std::string joint = "aligned", int selection = 0, int placement = 0,
              std::string name = "lab:joint") {
        auto data = Tag::compound();
        data.set("id",Tag::string("minecraft:jigsaw"));
        data.set("name",Tag::string(std::move(name)));
        data.set("target",Tag::string("lab:joint"));
        data.set("pool",Tag::string(std::move(pool)));
        data.set("final_state",Tag::string(std::move(final)));
        data.set("joint",Tag::string(std::move(joint)));
        data.set("selection_priority",Tag::int_(selection));
        data.set("placement_priority",Tag::int_(placement));
        add(p,"jigsaw",{{"orientation",std::move(orientation)}},std::move(data));
    }
    void save(const DensityPack& pack, const contracts::VersionBundle& bundle,
              std::string_view name, contracts::BlockPos extent) const {
        auto root = Tag::compound();
        root.set("DataVersion",Tag::int_(bundle.data_version));
        root.set("size",coordinates(extent.x,extent.y,extent.z));
        root.set("entities",Tag::list(TagType::end));
        root.set("palette",states);
        root.set("blocks",cells);
        jigsaw::save(pack,"data/lab/structure/" + std::string(name) + ".nbt",root);
    }
};

inline Tag table(std::string name, std::string id) {
    auto data = Tag::compound();
    data.set("id",Tag::string("minecraft:"+name));
    data.set("LootTable",Tag::string(std::move(id)));
    return data;
}

inline Pattern room() {
    Pattern part;
    part.port({0,0,0},"up_east","lab:roof","minecraft:waxed_copper_bulb[lit=true]","aligned",2,3);
    part.port({1,0,0},"down_north","minecraft:empty","minecraft:air","rollable");
    part.add({2,0,0},"decorated_pot",{{"facing","west"},{"waterlogged","false"},{"cracked","false"}},
             table("decorated_pot","minecraft:pots/trial_chambers/corridor"));
    part.add({3,0,0},"dispenser",{{"facing","up"},{"triggered","false"}},
             table("dispenser","minecraft:dispensers/trial_chambers/chamber"));
    auto cage = Tag::compound();
    cage.set("id",Tag::string("minecraft:trial_spawner"));
    cage.set("normal_config",Tag::string("minecraft:trial_chamber/breeze/normal"));
    cage.set("ominous_config",Tag::string("minecraft:trial_chamber/breeze/ominous"));
    part.add({4,0,0},"trial_spawner",{{"ominous","false"},{"trial_spawner_state","waiting_for_players"}},std::move(cage));
    auto vault = Tag::compound();
    vault.set("id",Tag::string("minecraft:vault"));
    part.add({5,0,0},"vault",{{"facing","north"},{"ominous","false"},{"vault_state","inactive"}},std::move(vault));
    return part;
}
} // namespace circuit::test::trial_sample
