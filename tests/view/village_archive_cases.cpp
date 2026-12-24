// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/anvil_village.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace store = server::anvil::village;
constexpr auto level = DimensionId::overworld;

store::Stacks sample_items() {
    return {
        [](const Tag& t) -> std::optional<ItemStack> {
            const auto name = t.find("id"), count = t.find("count");
            if (!name || !count || count->integer() <= 0 || count->integer() > 64) return {};
            const auto n = static_cast<std::uint8_t>(count->integer());
            if (name->text() == "minecraft:emerald") return ItemStack{items::emerald, n};
            if (name->text() == "minecraft:bread") return ItemStack{items::bread, n};
            return {};
        },
        [](const ItemStack& item) -> std::optional<Tag> {
            auto t = Tag::compound();
            t.set("id", Tag::string(item.item == items::emerald ? "minecraft:emerald" : "minecraft:bread"));
            t.set("count", Tag::int_(item.count));
            return t;
        }, {}, {}
    };
}

CIRCUIT_TEST("Anvil village records retain memories, prices and conversion data without silently dropping fields") {
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) for (bool infected : {false, true}) {
        const auto& version = **BundleRegistry::select_for_replay(release, portal_rules);
        Entity e{infected ? EntityKind::zombie_villager : EntityKind::villager};
        e.assign_spawn_id({24});
        e.uuid = {3, 9};
        e.position = {3.5, -60., 5.5};
        auto& v = e.edit_resident();
        v.profile.data = {VillagerType::taiga, Profession::farmer, 3, 110};
        v.profile.offers.push_back({{items::emerald, 1}, {}, {items::bread, 1}, 2, 4, 0, -2, 3, .1f, false});
        v.gossips.push_back({{1, 4}, GossipType::major_positive, 20});
        v.cooled = version.protocol == 769;
        v.attributes = {1};
        v.speed_attribute = true;
        if (infected) {
            v.curing = 152;
            v.healer = {1, 4};
            v.attack_attribute = 2;
            require(e.set_projectile_tags(EntityTags::make({"cure"}).value()), "retain infected entity tags");
            UndeadProfile gear;
            gear.equipment[0] = {items::bread, 2};
            require(e.zombie().loadout.set(gear), "equipment prepared");
        } else {
            v.home = VillageSite{level, {9, -60, 9}};
            v.work = VillageSite{level, {9, -60, 7}};
            v.last_work = 18;
            v.sleeping = true;
            e.position = {9.5, -59.4375, 9.5};
            v.last_slept = 22;
            v.last_woken = 21;
            v.inventory = {{items::bread, 2}};
            v.age = -250;
            v.food = 9;
            v.restock = 3;
            v.restocks = 1;
            v.decay = 8;
        }
        auto tag = Tag::compound();
        tag.set("id", Tag::string(std::string(entity_kind_name(e.kind))));
        tag.set("UUID", Tag::int_array({0, 3, 0, 9}));
        tag.set("OnGround", Tag::boolean(false));
        if (version.protocol == 769) tag.set("FallDistance", Tag::float_(0));
        else tag.set("fall_distance", Tag::double_(0));
        for (const auto& [key, point] : {std::pair{"Pos", e.position}, std::pair{"Motion", e.velocity}}) {
            auto& coords = tag.set(key, Tag::list(TagType::double_));
            for (double n : {point.x, point.y, point.z}) coords.push(Tag::double_(n));
        }
        const auto stacks = sample_items();
        require(store::write(tag, e, version, level, stacks), "resident fields");
        const auto& row = tag.find("Offers")->find("Recipes")->items().front();
        require(!row.find("maxUses") && row.find("rewardExp")->integer() == 0 && row.find("xp")->integer() == 0 &&
                row.find("demand")->integer() == -2, "default max uses omitted without losing explicit zeros");
        std::string_view reason;
        const auto load = [&] { return store::read(tag, e.kind, e.uuid, e.id, {}, version, level, stacks, reason); };
        if (!infected) {
            require(bool(tag.find("sleeping_pos")) == (version.protocol == 772) &&
                    bool(tag.find("SleepingX")) == (version.protocol == 769),
                    "sleep position matches the target release");
        }
        const auto restored = load();
        require(restored && restored->resident() == v && e.fields().tags().size() == restored->fields().tags().size(),
                "round trip village data");
        if (infected) require(restored->zombie().loadout == e.zombie().loadout, "equipment round trip");
        tag.set("Unknown", Tag::int_(42));
        require(!load(), "unknown resident data cannot disappear on conversion");
    }
}
}
} // namespace circuit::test
