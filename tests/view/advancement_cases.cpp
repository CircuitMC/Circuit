// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/advancement_event.hpp"
#include "../../src/server/command_target.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
namespace adv = server::advancement;

server::RecipeBook tree() {
    server::RecipeBook book;
    book.journal = true;
    const auto add = [&](std::string name, std::string parent, bool hidden = false) {
        auto& node = book.advancements.emplace_back();
        node.id = "demo:" + name;
        if (!parent.empty()) node.parent = "demo:" + parent;
        node.display.emplace().hidden = hidden;
        node.criteria.emplace_back().name = "first";
        node.criteria.emplace_back().name = "second";
        node.requirements = {{0, 1}};
        book.advancement_ids.emplace(node.id, book.advancements.size() - 1);
    };
    add("a", "");
    add("b", "a");
    add("c", "b");
    add("d", "c");
    add("secret", "a", true);
    add("last", "secret");
    add("lost", "missing");
    add("f", "g");
    add("g", "f");
    server::arrange_advancements(book);
    return book;
}

CIRCUIT_TEST("advancements reveal two steps, completed descendants, hidden branches and removed paths") {
    const auto book = tree();
    server::PlayerBook state;
    std::set<std::size_t> visible;
    server::Unlocks recipes;
    require(book.order.size() == 6 && book.roots.size() == 1, "cycles and missing parents have no tree");
    require(server::advancement_changes(book, state, visible, true).empty(), "nothing earned");
    const auto change = [&](std::size_t index, bool grant) {
        state.changed.clear();
        require(server::change_advancement(book, state, grant, index, {}, recipes), "changed node");
        return server::advancement_changes(book, state, visible, false);
    };
    require(change(0, true).added.size() == 3 && visible == std::set<std::size_t>{0, 1, 2}, "visible depth");
    require(change(5, true).added.size() == 2 && visible.contains(4), "reveal hidden parent");
    require(change(0, false).removed.size() == 2 && visible == std::set<std::size_t>{0, 4, 5}, "retain completed branch");
    require(change(5, false).removed.size() == 3 && visible.empty(), "conceal final path");
    require(server::advancement_group(book, "from", 1).size() == 3 &&
            server::advancement_group(book, "until", 2).size() == 3 &&
            server::advancement_group(book, "through", 2).size() == 4, "ancestors and descendants exclude siblings");
}

CIRCUIT_TEST("named alternatives and unresolved pack entries survive without reissuing rewards") {
    auto book = tree();
    server::PlayerBook state;
    server::Unlocks recipes;
    require(server::change_advancement(book, state, true, 0, 0, recipes) &&
            server::change_advancement(book, state, true, 0, 1, recipes) && state.earned.size() == 1, "one crossing");
    require(!server::change_advancement(book, state, true, 0, {}, recipes), "already satisfied");
    state.unavailable.recipes["gone:recipe"] = true;
    state.unavailable.advancements["gone:node"]["objective"] = 1250;
    state.settings[5] = true;
    const auto saved = server::save_book(book, state).value();
    auto restored = server::restore_book(book, saved);
    require(restored.earned.empty() && !restored.dirty && restored.done.contains(0) && restored.settings[5] &&
            server::save_book(book, restored) == saved, "a cold load preserves criteria and unavailable names");
    require(server::revoke(book, restored, 0, 1) && restored.done.contains(0), "remaining alternative still suffices");
    require(server::revoke(book, restored, 0, 0) && !restored.done.contains(0) &&
            server::change_advancement(book, restored, true, 0, 0, recipes) && restored.earned.size() == 1, "earn again");
    server::CommandPlayer candidate{player, "Alice", spawn, 0};
    candidate.advancement_data = &book;
    candidate.advancements = &restored;
    const auto counts = [&](std::string_view selector) {
        return server::select_command_audience(selector, player, std::span{&candidate, 1}).size();
    };
    require(counts("@a[advancements={demo:a={first=true,second=false},demo:b=false}]") == 1 &&
            !counts("@a[advancements={demo:a=false}]") && !counts("@a[advancements={demo:missing=false}]") &&
            !counts("@a[advancements={demo:a={absent=false}}]"), "unavailable criteria cannot establish a negative");
}

CIRCUIT_TEST("missing advancement tags cannot establish a match even under inversion") {
    const data::DataPacks packs{};
    adv::Entity actor;
    actor.type = "minecraft:player";
    adv::Event event{"minecraft:tick"};
    event.packs = &packs;
    event.player = &actor;
    const auto direct = auth::Json::parse(R"({"player":{"type":"#demo:missing"}})").value();
    const auto inverted = auth::Json::parse(R"({"player":[{"condition":"minecraft:inverted","term":{
        "condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"#demo:missing"}}}]})").value();
    require(!adv::matches(direct, event) && !adv::matches(inverted, event), "no tag membership evidence");
}

CIRCUIT_TEST("event predicates use matching items, original equipment, location and a confirmed damage source") {
    adv::Location here;
    here.position = {1, 73, 1};
    here.biome = "minecraft:forest";
    here.dimension = "minecraft:overworld";
    adv::Location there;
    there.position = {31, 73, 41};
    adv::Entity actor, victim;
    actor.type = "minecraft:player";
    actor.location = &here;
    actor.equipment["feet"] = {*items::by_name("minecraft:leather_boots"), 1};
    victim.type = "minecraft:skeleton";
    victim.location = &there;
    adv::Event event{"minecraft:player_killed_entity"};
    event.player = &actor;
    event.actors["entity"] = &victim;
    const auto matches = [&](std::string_view json) {
        return adv::matches(auth::Json::parse(json).value(), event);
    };
    require(matches(R"({"entity":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:skeleton","distance":{"horizontal":{"min":50}}}}]})") &&
            !matches(R"({"entity":{"distance":{"horizontal":{"min":50.01}}}})"), "inclusive distance");
    require(matches(R"({"player":{"location":{"biomes":"minecraft:forest"},"equipment":{"feet":{"items":"leather_boots"}}}})") &&
            !matches(R"({"player":[{"condition":"minecraft:inverted","term":{"condition":"minecraft:unknown"}}]})"),
            "missing evidence does not become success under inversion");
    here.structures_known = true;
    here.structures = {"minecraft:village_plains"};
    here.unresolved_structures = {"minecraft:stronghold"};
    require(matches(R"({"player":{"location":{"structures":"village_plains"}}})") &&
            !matches(R"({"player":{"location":{"structures":"stronghold"}}})") &&
            !matches(R"({"player":[{"condition":"minecraft:inverted","term":{"condition":"minecraft:entity_properties","entity":"this","predicate":{"location":{"structures":"stronghold"}}}}]})") &&
            matches(R"({"player":[{"condition":"minecraft:inverted","term":{"condition":"minecraft:entity_properties","entity":"this","predicate":{"location":{"structures":"desert_pyramid"}}}}]})"),
            "an unavailable source cannot prove a negative for the referenced type");
    const std::array inventory{ItemStack{items::stone, 2}, ItemStack{items::dirt, 1}, ItemStack{}};
    event.inventory = inventory;
    event.items["item"] = inventory[0];
    require(matches(R"({"items":[{"items":"stone"},{"items":"dirt"}],"slots":{"empty":1,"occupied":2}})") &&
            !matches(R"({"items":[{"items":"dirt"}]})"), "one item tests the changed stack, many test inventory");
    adv::Damage hit{.dealt = 2, .taken = 0, .blocked = true, .type = "minecraft:arrow"};
    event.damage = &hit;
    require(matches(R"({"damage":{"blocked":true,"dealt":{"min":2},"taken":0}})") &&
            !matches(R"({"damage":{"blocked":false}})"), "damage conditions");
}

} // namespace
} // namespace circuit::test::avatar
