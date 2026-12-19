// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/protocol/sound_tables.hpp"
#include <string_view>
#include <unordered_set>

namespace circuit::test {
namespace {

CIRCUIT_TEST("sound event tables retain both wire registries and their version-specific indices") {
    using protocol::detail::sound_table;
    for (int version : {769, 772}) {
        const auto names = sound_table(version);
        const bool modern = version == 772;
        require(names.size() == (modern ? 1728u : 1651u), "complete sound event registry");
        std::unordered_set<std::string_view> distinct;
        for (const auto name : names) {
            require(name.starts_with("minecraft:") && name.size() > 10, "qualified sound event");
            require(distinct.emplace(name).second, "one wire id per sound event");
        }
        require(names.front() == "minecraft:entity.allay.ambient_with_item" &&
                names[70] == "minecraft:item.armor.equip_generic" && names[155] == "minecraft:block.bell.use",
                "shared allay, equipment and bell indices");
        require(names[modern ? 755 : 730] == "minecraft:item.goat_horn.sound.0" &&
                names[modern ? 762 : 737] == "minecraft:item.goat_horn.sound.7",
                "registered horn sounds move with their registry");
        require(names[modern ? 1726 : 1650] == "minecraft:event.mob_effect.raid_omen", "raid omen index");
        if (modern) {
            require(names[699] == "minecraft:entity.happy_ghast.ambient" &&
                    names[1297] == "minecraft:item.shears.snip" && names.back() == "minecraft:item.saddle.unequip",
                    "new mob, shearing and saddle sounds");
        } else {
            require(!distinct.contains("minecraft:entity.happy_ghast.ambient") &&
                    !distinct.contains("minecraft:item.shears.snip") && !distinct.contains("minecraft:item.saddle.unequip"),
                    "later sounds have no legacy aliases");
        }
    }
    for (int protocol : {-1, 0, 768, 770, 771, 773})
        require(sound_table(protocol).empty(), "unknown protocols must not select another release's table");
}

} // namespace
} // namespace circuit::test
