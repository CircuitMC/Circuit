// SPDX-License-Identifier: AGPL-3.0-only
// Custom statistics of actions on blocks and of rides: one for each action,
// a hundred for each block of way.
#include "advancement_trial.hpp"

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("actions on blocks count their statistics once each") {
    const Probes none({});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, none);
        if (!t) continue;
        const auto count = [&](std::string_view name) {
            return t->h->engine->player(player)->statistics.get(contracts::StatisticKind::custom, "minecraft:" + std::string(name));
        };
        const auto hold = [&](std::string_view item) {
            t->run("item replace entity @s weapon.mainhand with minecraft:" + std::string(item));
        };
        const auto once = [&](std::string_view name, std::string_view block, std::string_view item, float height = 1.f, int face = 1) {
            t->run("setblock 0 0 2 air");
            t->run("setblock 0 0 2 minecraft:" + std::string(block));
            hold(item);
            require(!count(name), name);
            t->use(0, 0, 2, face, height);
            require(count(name) == 1, name);
        };
        once("fill_cauldron", "cauldron", "water_bucket");
        once("use_cauldron", "water_cauldron[level=3]", "glass_bottle");
        once("clean_armor", "water_cauldron[level=3]",
             t->h->bundle.protocol == 772 ? "leather_boots[dyed_color=255]" : "leather_boots[dyed_color={rgb:255}]");
        once("clean_shulker_box", "water_cauldron[level=3]", "red_shulker_box");
        once("clean_banner", "water_cauldron[level=3]", R"(white_banner[banner_patterns=[{pattern:"minecraft:cross",color:"red"}]])");
        once("interact_with_campfire", "campfire", "beef");
        once("play_record", "jukebox", "music_disc_cat");
        once("pot_flower", "flower_pot", "poppy");
        once("tune_noteblock", "note_block", "air");
        once("bell_ring", "bell[facing=south]", "air", .5f, 3);
        // Hitting the block plays it as it is.
        t->run("setblock 0 0 2 note_block[note=4]");
        const auto hit = [&](int status) {
            t->h->input(t->h->play("player_action").varint(status).position({0, 0, 2}).u8(1).varint(++t->clicks).take());
            t->ticks(2);
        };
        require(!count("play_noteblock"), "no blow yet");
        const auto tuned = t->h->engine->block(level, {0, 0, 2});
        hit(0);
        require(count("play_noteblock") == 1 && count("tune_noteblock") == 1 && t->h->engine->block(level, {0, 0, 2}) == tuned,
                "a blow plays the block and leaves its note");
        hit(1);
        require(count("play_noteblock") == 1, "letting go plays nothing");
        t->run("setblock 0 0 2 stone");
        hit(0);
        hit(1);
        require(count("play_noteblock") == 1, "a blow against stone");
        t->run("gamemode creative");
        once("eat_cake_slice", "cake", "air");
        t->run("gamemode survival");
        // What does nothing counts nothing.
        hold("stick");
        t->run("setblock 0 0 2 campfire");
        t->use(0, 0, 2);
        require(count("interact_with_campfire") == 1, "a stick on a campfire");
        // /summon takes no owner for an arrow yet, so the player shoots.
        t->teleport("tp @s 0.5 0 4.2");
        t->run("setblock 0 1 6 target");
        t->run("item replace entity @s hotbar.0 with minecraft:bow");
        t->run("item replace entity @s hotbar.1 with minecraft:arrow");
        t->h->tick({contracts::PlayerBow{player, hotbar_first, 20, 0, 0, 4198}});
        t->ticks(10);
        require(count("target_hit") == 1, "an arrow into a target");
    }
}

CIRCUIT_TEST("a ride in a minecart counts the way it rolled") {
    const Probes none({});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, none);
        if (!t) continue;
        const auto count = [&] {
            return t->h->engine->player(player)->statistics.get(contracts::StatisticKind::custom, "minecraft:minecart_one_cm");
        };
        t->run("fill 0 -1 3 12 -1 3 redstone_block");
        t->run("fill 0 0 3 12 0 3 powered_rail[shape=east_west,powered=true]");
        t->run("summon minecart 1.5 0 3.5");
        t->run("ride @s mount @e[type=minecart,limit=1]");
        require(!count(), "boarding is no ride");
        t->run("setblock 0 0 3 stone"); // a powered rail pushes a resting cart off a block
        const auto from = t->h->engine->player(player)->avatar->position.x;
        t->ticks(10);
        const auto way = 100 * (t->h->engine->player(player)->avatar->position.x - from);
        require(way > 100 && count() > 0.9 * way && count() < 1.2 * way + 50, "about a hundred for each block");
    }
}

CIRCUIT_TEST("a ride in a boat counts the way its passenger steered it") {
    const Probes none({});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, none);
        if (!t) continue;
        const auto count = [&] {
            return t->h->engine->player(player)->statistics.get(contracts::StatisticKind::custom, "minecraft:boat_one_cm");
        };
        SummonEntity boat{"minecraft:oak_boat", {.5, 1., 2.5}, {}};
        boat.boat.emplace().no_gravity = true;
        t->h->selected({});
        t->h->tick({boat});
        const auto frames = t->h->selected({t->h->packet("add_entity")});
        require(frames.size() == 1, "the boat is seen");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        t->h->input(t->h->play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        t->ticks(1);
        t->h->confirm(++t->teleports);
        t->ticks(1);
        require(t->h->engine->player(player)->avatar->vehicle.value && !count(), "boarding is no ride");
        const auto from = t->h->engine->player(player)->avatar->position.x;
        for (double x : {.25, 0., -.5})
            t->h->input(t->h->play("move_vehicle").f64(x).f64(1.).f64(2.5).f32(45.f).f32(0.f).boolean(false).take()), t->ticks(1);
        const auto way = std::abs(t->h->engine->player(player)->avatar->position.x - from);
        require(way > .4 && count() == 100, "a block westward in three moves");
    }
}

} // namespace
} // namespace circuit::test::avatar
