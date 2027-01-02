// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/entity_defaults.hpp"
#include "../../src/server/snbt.hpp"
#include <algorithm>
#include <circuit/server/anvil.hpp>
#include <format>

namespace {
using namespace circuit::test;
namespace host = circuit::server;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;

Tag complete(std::string_view kind, std::string_view data, int protocol) {
    auto tag = host::saved_entity(kind, host::snbt::read(data, 0, protocol == 772).value().tag, protocol).value();
    auto pos = Tag::list(TagType::double_);
    for (const double v : {8.5, 80., 8.5}) pos.push(Tag::double_(v));
    tag.set("Pos", std::move(pos));
    tag.set("UUID", Tag::int_array({1, 2, 3, 4}));
    return tag;
}

// Kinds that Circuit does not read from the save format yet. A summon with
// data that their own rules do not know is refused. The loader itself gives
// frames and paintings their place, which this case leaves out.
constexpr std::string_view unread =
    " area_effect_cloud glow_item_frame item item_frame leash_knot lightning_bolt painting";

CIRCUIT_TEST("summoned kinds load their default data and write it back") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        std::string_view all = bundle.protocol == 772 ? host::saved_772 : host::saved_769;
        std::string refused, changed;
        while (!all.empty()) {
            const auto line = all.substr(0, all.find('\n'));
            all.remove_prefix(line.size() + 1);
            if (line.starts_with('=')) continue;
            const auto kind = line.substr(0, line.find(' '));
            const auto tag = complete(kind, "{Tags:[\"x\"]}", bundle.protocol);
            const auto body = host::anvil::read_entity(bundle, {}, DimensionId::overworld, tag);
            const auto back = body ? host::anvil::write_entity(bundle, {}, DimensionId::overworld, {&*body}) : std::unexpected(body.error());
            if (!back) {
                refused += std::format(" {}", kind);
                continue;
            }
            const auto given = circuit::protocol::nbt::canonical(tag), got = circuit::protocol::nbt::canonical(*back);
            for (const auto& key : given.keys())
                if (const auto *value = got.find(key), *was = given.find(key); !value || !(*value == *was)) {
                    if (value && value->type() == TagType::list && was->type() == TagType::list && value->items().empty() && was->items().empty())
                        continue; // written without the type of its elements
                    // The official servers list the same attributes in varying order.
                    if (value && key == "attributes" && std::ranges::is_permutation(value->items(), was->items())) continue;
                    changed += std::format(" {}.{}{}", kind, key, value ? "" : "?");
                }
        }
        std::string expected(unread);
        if (bundle.protocol == 769) expected.insert(expected.find(" glow_item_frame"), " end_crystal");
        require(refused == expected, std::format("{}: refused{}", version, refused));
        // Bodies in flight are written with the fire timer of their first tick,
        // and two of them without fields that have their default.
        const std::string_view kept = bundle.protocol == 769 ?
            " experience_orb.Fire falling_block.Fire falling_block.Invulnerable? falling_block.PortalCooldown? tnt.Fire tnt.Invulnerable? tnt.PortalCooldown?" :
            " falling_block.Fire falling_block.Invulnerable? falling_block.PortalCooldown? tnt.Fire tnt.Invulnerable? tnt.PortalCooldown?";
        require(changed == kept, std::format("{}: changed{}", version, changed));
    }
}

CIRCUIT_TEST("villagers and their cures are summoned with the data that the village scenes give") {
    constexpr std::string_view offers = "Offers:{Recipes:[{buy:{id:\"minecraft:emerald\",count:24},buyB:{id:\"book\",count:2},"
        "sell:{id:\"minecraft:clock\"},uses:0,maxUses:16,xp:65,priceMultiplier:0.2f,rewardExp:1b}]}";
    constexpr std::string_view job = "VillagerData:{profession:\"minecraft:librarian\",level:3}";
    const std::array<std::pair<std::string_view, std::string>, 6> all{{
        {"villager", std::format("{{Tags:[\"x\"],{},{}}}", job, offers)},
        {"villager", std::format("{{Tags:[\"x\"],Xp:70,FoodLevel:5b,Inventory:[{{id:\"minecraft:bread\",count:2}}],"
            "Gossips:[{{Target:[I;1,2,3,4],Type:\"minor_negative\",Value:30}}],{},{}}}", job, offers)},
        {"zombie_villager", std::format("{{Xp:1,active_effects:[{{id:\"weakness\",duration:900}}],{},{}}}", job, offers)},
        {"zombie_villager", "{active_effects:[{id:\"minecraft:weakness\",duration:900,amplifier:0b,show_icon:1b}]}"},
        {"zombie", "{NoAI:1b,active_effects:[{id:\"minecraft:fire_resistance\",duration:2000}]}"},
        {"wandering_trader", std::format("{{Tags:[\"x\"],DespawnDelay:2000,{}}}", offers)}}};
    std::string wrong;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (const auto& [kind, data] : all) {
            const auto body = host::anvil::read_entity(bundle, {}, DimensionId::overworld, complete(kind, data, bundle.protocol));
            if (!body) {
                wrong += std::format("\n{} {} {}: {}", version, kind, data, body.error());
                continue;
            }
            if (data.contains("Offers")) {
                const auto& sale = body->resident().profile.offers.at(0);
                require(sale.sell.count == 1 && sale.second.count == 2 && sale.max_uses == 16 && sale.xp == 65 && sale.reward, "the offer is the one given");
            }
            if (data.contains("active_effects")) require(body->animal_effects().size() == 1, "the effect is on it");
        }
    }
    require(wrong.empty(), wrong);
}
} // namespace
