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
        t->run("gamemode creative");
        once("eat_cake_slice", "cake", "air");
        t->run("gamemode survival");
        // What does nothing counts nothing.
        hold("stick");
        t->run("setblock 0 0 2 campfire");
        t->use(0, 0, 2);
        require(count("interact_with_campfire") == 1, "a stick on a campfire");
        t->teleport("tp @s 4.5 0 0.5");
        t->run("setblock 0 1 6 target");
        t->run(R"(summon arrow 0.5 1.5 3 {Motion:[0.0d,0.0d,1.0d],NoGravity:1b,Owner:[I;0,1,0,5]})");
        t->ticks(20);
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
        t->run("data merge entity @e[type=minecart,limit=1] {Motion:[0.4d,0.0d,0.0d]}");
        const auto from = t->h->engine->player(player)->avatar->position.x;
        t->ticks(10);
        const auto way = 100 * (t->h->engine->player(player)->avatar->position.x - from);
        require(way > 100 && count() > 0.9 * way && count() < 1.2 * way + 50, "about a hundred for each block");
    }
}

} // namespace
} // namespace circuit::test::avatar
