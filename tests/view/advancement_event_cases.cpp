// SPDX-License-Identifier: AGPL-3.0-only
// Triggers of single actions. When each fires, and what its conditions see,
// is as both official servers did it for the same action
// (phase3-20261223/packs/advancement_triggers, 2 and 3).
#include "advancement_trial.hpp"
#include "../../src/server/item_argument.hpp"

namespace circuit::test::avatar {
namespace {
using V = std::map<std::string, std::pair<std::string, std::string>>;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr auto alice = "[I;0,1,0,5]"; // the key of `player`

std::string entity(std::string_view field, std::string_view predicate) {
    return std::format(R"({{"{}":[{{"condition":"minecraft:entity_properties","entity":"this","predicate":{}}}]}})", field, predicate);
}

CIRCUIT_TEST("uses of blocks fire by whether the block or the item answered") {
    const Probes probes(V{
        {"own", {"default_block_use", "{}"}},
        {"item", {"item_used_on_block", "{}"}},
        {"either", {"any_block_use", "{}"}},
        {"lever", {"any_block_use", R"({"location":[{"condition":"minecraft:location_check","predicate":{"block":{"blocks":"minecraft:lever"}}}]})"}},
        {"stick", {"any_block_use", R"({"location":[{"condition":"minecraft:match_tool","predicate":{"items":"minecraft:stick"}}]})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const auto fired = [&](bool own, bool item, std::string_view what) {
            require(t->has("own") == own && t->has("item") == item && t->has("either") == (own || item), what);
        };
        t->run("setblock 2 0 2 lever[face=floor]");
        t->run("setblock 0 0 2 iron_trapdoor");
        t->use(2, 0, 2);
        fired(true, false, "a lever by hand");
        require(t->has("lever") && !t->has("stick"), "the location sees the lever");
        t->clear();
        t->use(0, 0, 2);
        fired(false, false, "an iron trapdoor does nothing");
        t->use(1, -1, 2);
        fired(false, false, "a plain block does nothing");
        t->run("item replace entity @s weapon.mainhand with minecraft:stick 5");
        t->use(2, 0, 2);
        fired(true, false, "a lever with a stick");
        require(t->has("stick"), "the location sees the hand");
        t->clear();
        t->use(1, -1, 2);
        fired(false, false, "a stick on a plain block");
        t->run("item replace entity @s weapon.mainhand with minecraft:dirt 5");
        t->use(1, -1, 1);
        fired(false, true, "dirt on a plain block");
        t->clear();
        t->sneak(true);
        t->use(2, 0, 2);
        fired(false, true, "dirt on a lever while sneaking");
        t->sneak(false);
    }
}

CIRCUIT_TEST("each loss of durability fires its trigger with what is left") {
    const Probes probes(V{
        {"any", {"item_durability_changed", "{}"}},
        {"one", {"item_durability_changed", R"({"delta":-1,"durability":60,"item":{"items":"minecraft:flint_and_steel"}})"}},
        {"up", {"item_durability_changed", R"({"delta":{"min":1}})"}},
        {"broke", {"item_durability_changed", R"({"durability":0})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const auto light = [&](std::string_view tool) {
            t->run("setblock 1 0 2 air");
            t->run("item replace entity @s weapon.mainhand with minecraft:flint_and_steel" + std::string(tool));
            t->use(1, -1, 2);
        };
        t->run("item replace entity @s weapon.mainhand with minecraft:flint_and_steel");
        t->run("item replace entity @s weapon.mainhand with minecraft:flint_and_steel[damage=20]");
        t->ticks(2);
        require(!t->has("any"), "a replaced stack was not worn");
        light("[damage=3]");
        require(t->has("one") && !t->has("up") && !t->has("broke"), "one point");
        t->clear();
        light("[damage=63]");
        require(t->has("broke"), "the last point");
        t->clear();
        light("[unbreakable={}]");
        require(!t->has("any"), "an unbreakable tool");
        t->run("gamemode creative");
        light("");
        require(!t->has("any"), "a creative player");
    }
}

CIRCUIT_TEST("a target hit by a player's projectile fires with its signal") {
    const Probes probes(V{
        {"any", {"target_hit", "{}"}},
        {"middle", {"target_hit", R"({"signal_strength":15})"}},
        {"arrow", {"target_hit", entity("projectile", R"({"type":"minecraft:arrow"})")}},
        {"far", {"target_hit", entity("projectile", R"({"distance":{"horizontal":{"min":30}}})")}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        t->teleport("tp @s 4.5 0 0.5");
        t->run("setblock 0 1 6 target");
        t->run("summon arrow 0.5 1.5 3 {Motion:[0.0d,0.0d,3.0d]}");
        t->ticks(30);
        require(!t->has("any"), "an arrow of nobody");
        // From near enough that neither its spread nor its fall leaves the
        // middle; /summon takes no owner for an arrow yet.
        t->teleport("tp @s 0.5 0 4.2");
        t->run("item replace entity @s hotbar.0 with minecraft:bow");
        t->run("item replace entity @s hotbar.1 with minecraft:arrow");
        t->h->tick({contracts::PlayerBow{player, hotbar_first, 20, 0, 0, 4198}});
        t->ticks(10);
        require(t->has("any") && t->has("middle") && t->has("arrow") && !t->has("far"), "an arrow of the player");
    }
}

CIRCUIT_TEST("thrown items fire for who picks them up") {
    const Probes probes(V{
        {"gold", {"thrown_item_picked_up_by_entity", R"({"item":{"items":"minecraft:gold_ingot"},"entity":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:piglin","flags":{"is_baby":false}}}]})"}},
        {"mine", {"thrown_item_picked_up_by_player", "{}"}},
        {"from_zombie", {"thrown_item_picked_up_by_player", entity("entity", R"({"type":"minecraft:zombie"})")}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const auto own = [&](std::string_view kind, Vec3 at) {
            t->h->tick({SetPlayerSlot{player, hotbar_first, {items::by_name(kind).value(), 1}}});
            t->h->tick({DropItem{player, hotbar_first, false, at, {}}});
        };
        own("minecraft:stick", {.5, 0, .5});
        t->ticks(60);
        require(!t->has("mine"), "an own throw");
        // Neither /summon nor /data takes a thrower for an item yet, so the
        // world is opened with one.
        t->run("difficulty normal"); // the world starts peaceful and keeps no zombie
        t->run("kill @e[type=item]");
        t->run("summon zombie 6 0 6 {NoAI:1b}");
        t->run(R"(summon item 0.5 0 0.5 {Item:{id:"minecraft:stick",count:1},PickupDelay:32767})");
        auto state = t->h->engine->dump();
        std::optional<entity::Uuid> zombie;
        for (const auto& e : state.level(level).entities)
            if (e.kind == EntityKind::zombie) zombie = e.uuid;
        require(zombie.has_value(), "a zombie");
        for (auto& e : state.level(level).entities)
            if (e.kind == EntityKind::item) {
                require(e.set_item_thrower(zombie), "a thrower");
                e.item().pickup_delay = 0;
            }
        t = Trial::open(version, probes, &state);
        t->ticks(5);
        require(t->has("mine") && t->has("from_zombie"), "a throw of a zombie");
        t->run("item replace entity @s armor.head with minecraft:golden_helmet"); // else it hunts the player instead
        t->run("summon piglin 8.5 0 8.5 {IsImmuneToZombification:1b,CanPickUpLoot:1b}");
        own("minecraft:gold_ingot", {8.5, 0, 8.5});
        t->ticks(200);
        require(t->has("gold"), "a piglin takes the gold");
    }
}

CIRCUIT_TEST("a cured villager and a bolt of lightning fire for the players they concern") {
    const Probes probes(V{
        {"cured", {"cured_zombie_villager", R"({"zombie":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"flags":{"is_baby":false}}}],"villager":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:villager"}}]})"}},
        {"bolt", {"lightning_strike", "{}"}},
        {"beside", {"lightning_strike", R"({"bystander":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:villager"}}],"lightning":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"distance":{"absolute":{"max":30.0}},"type_specific":{"type":"minecraft:lightning","blocks_set_on_fire":0}}}]})"}},
        {"cow_beside", {"lightning_strike", entity("bystander", R"({"type":"minecraft:cow"})")}},
        {"channeled", {"channeled_lightning", "{}"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        t->run("difficulty normal"); // the world starts peaceful and keeps no zombie
        t->run("summon zombie_villager 3 0 3 {ConversionTime:10}");
        t->ticks(30);
        require(!t->has("cured"), "nobody cured this one");
        t->run(std::string("summon zombie_villager 3 0 5 {ConversionTime:10,ConversionPlayer:") + alice + "}");
        t->ticks(30);
        require(t->has("cured"), "the healer is told");
        t->run("gamerule doFireTick false");
        t->run("summon lightning_bolt 12 0 6");
        t->ticks(80);
        require(t->has("bolt") && t->has("beside") && !t->has("cow_beside") && !t->has("channeled"), "a bolt beside a villager");
    }
}

CIRCUIT_TEST("a crafter tells the players around it what it made") {
    const Probes probes(V{
        {"stick", {"crafter_recipe_crafted", R"({"recipe_id":"minecraft:stick"})"}},
        {"parts", {"crafter_recipe_crafted", R"({"recipe_id":"minecraft:stick","ingredients":[{"items":"#minecraft:planks"},{"items":"minecraft:oak_planks"}]})"}},
        {"other", {"crafter_recipe_crafted", R"({"recipe_id":"minecraft:crafter"})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        for (const auto& [x, told] : {std::pair{9.5, false}, std::pair{8.5, true}}) {
            t->teleport(std::format("tp @s {} 0 0.5", x));
            t->run("setblock 0 0 0 crafter[orientation=up_north]");
            t->h->tick({contracts::InsertItem{{0, 0, 0}, 0, {items::by_name("minecraft:oak_planks").value(), 1}},
                        contracts::InsertItem{{0, 0, 0}, 3, {items::by_name("minecraft:oak_planks").value(), 1}}});
            t->run("setblock 0 -1 0 redstone_block");
            t->ticks(10);
            require(t->has("stick") == told && t->has("parts") == told && !t->has("other"), "eight blocks away, not nine");
            t->run("setblock 0 -1 0 stone");
            t->run("setblock 0 0 0 air");
        }
    }
}

CIRCUIT_TEST("potions taken from a brewing stand and enchantments bought fire their triggers") {
    const Probes probes(V{
        {"brewed", {"brewed_potion", "{}"}},
        {"swift", {"brewed_potion", R"({"potion":"minecraft:swiftness"})"}},
        {"enchanted", {"enchanted_item", R"({"item":{"predicates":{"minecraft:enchantments":[{}]}}})"}},
        {"cheap", {"enchanted_item", R"({"levels":1})"}},
        {"dear", {"enchanted_item", R"({"levels":3})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        constexpr BlockPos stand{0, 0, 2};
        t->run("setblock 0 0 2 brewing_stand");
        const auto potion = server::item_argument("minecraft:potion[potion_contents=\"minecraft:swiftness\"]",
            *protocol::ContentTables::for_protocol(t->h->bundle.protocol), t->h->wire.components(), {});
        require(potion.has_value(), "a potion");
        t->h->tick({contracts::InsertItem{stand, 0, potion->stack},
                    contracts::InsertItem{stand, 2, {items::by_name("minecraft:glass_bottle").value(), 1}}});
        const auto click = [&](std::int16_t slot, std::uint8_t mode) {
            t->h->tick({contracts::ContainerClick{player, stand, slot, 0, mode, false, {}, {}}});
            t->ticks(1);
        };
        t->use(0, 0, 2);
        click(2, 1);
        require(!t->has("brewed"), "an empty bottle");
        click(0, 0);
        require(t->has("brewed") && t->has("swift"), "a potion picked up");
        t->clear();
        click(0, 0);
        require(!t->has("brewed"), "a potion put back");

        constexpr BlockPos table{0, 0, 4};
        t->run("setblock 0 0 4 enchanting_table");
        t->run("xp set @s 40 levels");
        t->h->input(t->h->play("container_close").varint(1).take());
        t->ticks(1);
        t->use(0, 0, 4);
        // Put in by the player's own clicks: these make the table's offers.
        t->h->tick({SetPlayerSlot{player, hotbar_first, {items::by_name("minecraft:diamond_sword").value(), 1}},
                    SetPlayerSlot{player, hotbar_first + 1, {items::by_name("minecraft:lapis_lazuli").value(), 20}}});
        t->h->tick({contracts::ContainerClick{player, table, 29, 0, 1, false, {}, {}}});
        t->h->tick({contracts::ContainerClick{player, table, 30, 0, 1, false, {}, {}}});
        t->h->tick({contracts::ContainerButton{player, table, 0, false}});
        t->ticks(1);
        require(t->has("enchanted") && t->has("cheap") && !t->has("dear"), "the first offer costs one level");
    }
}

CIRCUIT_TEST("a broken nest tells how many bees stayed in it") {
    const Probes probes(V{
        {"any", {"bee_nest_destroyed", "{}"}},
        {"two", {"bee_nest_destroyed", R"({"num_bees_inside":2})"}},
        {"nest", {"bee_nest_destroyed", R"({"block":"minecraft:bee_nest"})"}},
        {"silk", {"bee_nest_destroyed", R"({"item":{"predicates":{"minecraft:enchantments":[{"enchantments":"minecraft:silk_touch"}]}}})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const std::string silk = t->h->bundle.protocol == 772 ? "[enchantments={silk_touch:1}]" : "[enchantments={levels:{silk_touch:1}}]";
        const auto bee = R"({entity_data:{id:"minecraft:bee"},ticks_in_hive:0,min_ticks_in_hive:2400})";
        // The one that lets its bees out comes last: no nest goes where a bee flies.
        for (const auto& [block, gentle] : {std::pair<std::string_view, bool>{"bee_nest", true}, std::pair<std::string_view, bool>{"beehive", true},
                                            std::pair<std::string_view, bool>{"bee_nest", false}}) {
            t->clear();
            t->run("setblock 2 0 2 air");
            t->run(std::format("item replace entity @s weapon.mainhand with minecraft:{}[bees=[{},{}]]", block, bee, bee));
            t->use(2, -1, 2);
            t->run("item replace entity @s weapon.mainhand with minecraft:diamond_axe" + (gentle ? silk : ""));
            t->h->tick({contracts::PlayerBreak{player, {2, 0, 2}, true}});
            t->ticks(1);
            require(t->has("any") && t->has("two") == gentle && t->has("silk") == gentle &&
                    t->has("nest") == (block == "bee_nest"), "the bees left inside");
        }
    }
}

CIRCUIT_TEST("a kill counts beside a catalyst up to its hearing") {
    const Probes probes(V{
        {"pig", {"kill_mob_near_sculk_catalyst", entity("entity", R"({"type":"minecraft:pig"})")}},
        {"blow", {"kill_mob_near_sculk_catalyst", R"({"killing_blow":{"tags":[{"id":"minecraft:is_player_attack","expected":true}]}})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        for (const auto& [x, near] : {std::pair{8, false}, std::pair{7, true}}) {
            t->run(std::format("setblock {} -1 0 sculk_catalyst", x));
            t->run("summon pig 0.5 0 2.5");
            t->run("kill @e[type=pig]");
            t->ticks(25);
            require(!t->has("pig"), "nobody killed it");
            t->run("summon pig 0.5 0 2.5");
            t->run("damage @e[type=pig,limit=1] 100 minecraft:player_attack by @s");
            t->ticks(1);
            require(t->has("pig") == near && t->has("blow") == near, "seven blocks, not eight");
            t->run(std::format("setblock {} -1 0 stone", x));
        }
    }
}

CIRCUIT_TEST("the fall after a wind charge fires in the air and a quiet landing beside a sensor") {
    const Probes probes(V{
        {"thrown", {"fall_after_explosion", "{}"}},
        {"charge", {"fall_after_explosion", entity("cause", R"({"type":"minecraft:wind_charge"})")}},
        {"three", {"fall_after_explosion", R"({"distance":{"y":{"min":3}}})"}},
        {"four", {"fall_after_explosion", R"({"distance":{"y":{"min":4}}})"}},
        {"quiet", {"avoid_vibration", "{}"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        t->run("summon wind_charge 0.5 1 0.5 {Motion:[0.0d,-1.0d,0.0d]}");
        t->ticks(1); // it bursts at the player's feet before they move
        for (double y : {1., 2., 3., 4.}) t->move(.5, y, .5, false);
        require(!t->has("thrown"), "still going up");
        t->move(.5, 3, .5, false);
        t->ticks(1); // what fired is written into the record in the next tick
        require(t->has("thrown") && t->has("charge") && t->has("three") && !t->has("four"), "the first step down");
        for (double y : {2., 1.}) t->move(.5, y, .5, false);
        t->move(.5, 0, .5, true);
        t->clear();
        t->run("setblock 3 0 0 sculk_sensor");
        // Two steps down: 1.21.4 counts a landing by what was fallen before it.
        for (double y : {1., .5}) t->move(.5, y, .5, false);
        t->move(.5, 0, .5, true);
        t->ticks(2);
        require(!t->has("quiet"), "a landing that is heard");
        t->sneak(true);
        t->move(.6, 0, .5, true);
        t->move(.8, 0, .5, true);
        require(!t->has("quiet"), "sneaking steps");
        for (double y : {1., .5}) t->move(.8, y, .5, false);
        t->move(.8, 0, .5, true);
        t->ticks(1);
        require(t->has("quiet"), "a landing that is not");
        require(!t->has("thrown"), "no explosion, no such fall");
    }
}

CIRCUIT_TEST("a raid tells who brought it and who won it") {
    const Probes probes(V{
        {"brought", {"voluntary_exile", "{}"}},
        {"won", {"hero_of_the_village", "{}"}},
    });
    const auto count = [](const Trial& t, std::string_view name) {
        return t.h->engine->player(player)->statistics.get(contracts::StatisticKind::custom, name);
    };
    for (auto version : versions) {
        auto seed = Trial::open(version, probes);
        if (!seed) continue;
        seed->run("difficulty normal");
        auto state = seed->h->engine->dump();
        // The omen's last ticks, in no village: the raid opens and is given up.
        auto omen = state;
        for (auto& inv : omen.players)
            if (inv.player == player) require(living::give(inv.avatar->living, 34, {0, 3, false, false, true}), "the omen");
        omen.raids.marks.push_back({player, {0, 0, 0}, level});
        auto bringer = Trial::open(version, probes, &omen);
        bringer->ticks(5);
        require(bringer->has("brought") && !bringer->has("won") && count(*bringer, "minecraft:raid_trigger") == 1,
                "the end of the omen opens the raid");

        // The last wave is dead. The bell somebody meets at is the village.
        seed->run("setblock 4 0 4 bell[facing=south]");
        seed->run("summon villager 6 0 6");
        state = seed->h->engine->dump();
        for (auto& e : state.level(level).entities)
            if (e.kind == EntityKind::villager) e.edit_resident().meeting = contracts::VillageSite{level, {4, 0, 4}};
        auto& raids = state.raids.levels[0];
        gameplay::Raid raid{.id = ++raids.last_id, .center = {4, 0, 4}, .cooldown = 0, .post = 38,
                            .omen = 1, .groups = 5, .waves = 5, .started = true, .heroes = {player}, .members = {}};
        raids.events.push_back(std::move(raid));
        auto winner = Trial::open(version, probes, &state);
        winner->ticks(10);
        require(winner->has("won") && !winner->has("brought") && count(*winner, "minecraft:raid_win") == 1,
                "the hero of the last wave");
    }
}

CIRCUIT_TEST("a trident with Channeling names those its lightning struck") {
    const Probes probes(V{
        {"any", {"channeled_lightning", "{}"}},
        {"cow", {"channeled_lightning", R"({"victims":[[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:cow"}}]]})"}},
        {"pig", {"channeled_lightning", R"({"victims":[[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:pig"}}]]})"}},
    });
    for (auto version : versions) {
        auto seed = Trial::open(version, probes);
        if (!seed) continue;
        seed->run("gamerule doFireTick false");
        seed->run("gamerule doWeatherCycle false");
        seed->run("summon cow 0.5 0 5.5");
        seed->run("item replace entity @s weapon.mainhand with minecraft:trident" + std::string(
            seed->h->bundle.protocol == 772 ? "[enchantments={channeling:1}]" : "[enchantments={levels:{channeling:1}}]"));
        for (bool storm : {false, true}) {
            auto state = seed->h->engine->dump();
            state.weather.raining = true;
            state.weather.thundering = storm;
            state.weather.rain_time = state.weather.thunder_time = 600;
            state.weather.rain_level = 1.f;
            state.weather.thunder_level = storm ? 1.f : 0.f;
            auto& e = state.level(level).entities.emplace_back(EntityKind::trident);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {97, 13};
            e.seeded = true;
            e.own_random = 19;
            e.position = {.5, .8, 2.5};
            e.velocity = {0., 0., 1.5};
            auto& spear = e.trident();
            spear.owner = player;
            spear.projectile = seed->h->engine->player(player)->slots[hotbar_first];
            spear.launched = spear.left_owner = true;
            spear.pickup = 1;
            spear.fire = seed->h->bundle.protocol == 769 ? -1 : 0;
            auto t = Trial::open(version, probes, &state);
            t->ticks(20);
            require(t->has("any") == storm && t->has("cow") == storm && !t->has("pig"), "only in a thunderstorm");
        }
    }
}

CIRCUIT_TEST("an allay that throws its item to its player fires for that player") {
    const Probes probes(V{
        {"any", {"allay_drop_item_on_block", "{}"}},
        {"stick", {"allay_drop_item_on_block", R"({"location":[{"condition":"minecraft:match_tool","predicate":{"items":"minecraft:stick"}}]})"}},
    });
    for (auto version : versions) {
        auto seed = Trial::open(version, probes);
        if (!seed) continue;
        seed->run("summon allay 0.5 0 3 {Silent:1b}");
        for (bool liked : {false, true}) {
            auto state = seed->h->engine->dump();
            for (auto& e : state.level(level).entities) {
                if (e.kind != EntityKind::allay) continue;
                auto& p = e.mob().edit_equipped().profile;
                p.inventory = {ItemStack{items::by_name("minecraft:stick").value(), 1}};
                if (liked) std::get<contracts::AllayData>(p.data).liked_player = player;
            }
            auto t = Trial::open(version, probes, &state);
            t->ticks(80);
            require(t->has("any") == liked && t->has("stick") == liked, "only for the one it likes");
        }
    }
}

CIRCUIT_TEST("shears take the armor off a horse before its saddle and fire their trigger") {
    const Probes probes(V{
        {"saddle", {"player_sheared_equipment", R"({"item":{"items":"minecraft:saddle"},"entity":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"type":"minecraft:horse"}}]})"}},
        {"armor", {"player_sheared_equipment", R"({"item":{"items":"minecraft:iron_horse_armor"}})"}},
    });
    auto t = Trial::open("java-1.21.8", probes);
    if (!t) return;
    t->run(R"(summon horse 1 0 3 {Tame:1b,equipment:{saddle:{id:"minecraft:saddle",count:1},body:{id:"minecraft:iron_horse_armor",count:1}}})");
    t->run("item replace entity @s weapon.mainhand with minecraft:shears");
    const auto spawned = t->h->selected({t->h->packet("add_entity")});
    require(!spawned.empty(), "the horse is seen");
    const auto number = protocol::open_packet(spawned.back())->fields.varint().value();
    const auto touch = [&](bool sneaking) {
        t->h->input(t->h->play("interact").varint(number).varint(0).varint(0).boolean(sneaking).take());
        t->ticks(2);
    };
    t->sneak(true);
    touch(true);
    require(!t->has("saddle") && !t->has("armor"), "not while sneaking");
    t->sneak(false);
    touch(false);
    require(t->has("armor") && !t->has("saddle"), "the armor comes off first");
    touch(false);
    require(t->has("saddle"), "then the saddle");
}

} // namespace
} // namespace circuit::test::avatar
