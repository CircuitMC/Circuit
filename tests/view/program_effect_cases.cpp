// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"

// What command blocks and command block minecarts do is presented like the
// same command of a player.
namespace circuit::test::scene {
namespace {
constexpr BlockPos block{6, 0, 1}, target{5, 0, 5};

CIRCUIT_TEST("a command block summons projectiles without the effects of a dispenser") {
    for (auto version : releases) for (const std::string kind : {"arrow", "spectral_arrow", "snowball", "egg", "ender_pearl",
            "experience_bottle", "small_fireball", "fireball", "wind_charge", "trident", "firework_rocket"}) {
        Scene h(version);
        h.program(block, "summon " + kind + " 5.5 3 5.5");
        const auto seen = h.look();
        require(seen.born.size() == 1 && !std::ranges::count(seen.effects, 1002) && !std::ranges::count(seen.effects, 1018) &&
                !std::ranges::count(seen.effects, 1051) && !std::ranges::count(seen.effects, 2000), "one " + kind);
        for (int i = 0; i < 3; ++i) h.tick();
    }
}

CIRCUIT_TEST("a command block in the turn of a dispenser leaves the dispenser's own effects") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({place(target, blocks::dispenser(Direction::up)), InsertItem{target, 0, {items::arrow, 2}}});
        // The dispenser's pulse is four ticks long, the block's one.
        h.tick({place(target.relative(Direction::east), blocks::redstone_block())});
        h.tick();
        h.drain();
        h.tick({h.cell(block, "command_block{auto:1b,Command:'summon arrow 2.5 3 5.5'}")});
        for (int i = 0; i < 4; ++i) h.tick();
        const auto seen = h.look();
        require(seen.born.size() == 2 && std::ranges::count(seen.effects, 1002) == 1 &&
                std::ranges::count(seen.effects, 2000) == 1, "two arrows, one launch");
    }
}

// The older release only accepts the one for trial spawners (observed).
struct Change { std::string_view first, second; bool always{}; };
constexpr Change changes[]{
    {"spawner{MaxNearbyEntities:6s,MinSpawnDelay:200s,MaxSpawnDelay:800s,SpawnData:{entity:{id:\"minecraft:cow\"}},"
     "Delay:400s,RequiredPlayerRange:16s,SpawnCount:4s,SpawnRange:4s}",
     "spawner{MaxNearbyEntities:6s,MinSpawnDelay:200s,MaxSpawnDelay:800s,SpawnData:{entity:{id:\"minecraft:pig\"}},"
     "Delay:500s,RequiredPlayerRange:16s,SpawnCount:4s,SpawnRange:4s}"},
    {"trial_spawner{spawn_data:{entity:{id:\"minecraft:cow\"}}}", "trial_spawner{spawn_data:{entity:{id:\"minecraft:pig\"}}}", true},
    {"suspicious_sand{item:{id:\"minecraft:egg\",count:1}}", "suspicious_sand{item:{id:\"minecraft:arrow\",count:1}}"},
};

CIRCUIT_TEST("a command block and a command minecart replace the data of a block that stays the same") {
    for (auto version : releases) for (const auto& c : changes) for (bool cart : {false, true}) {
        Scene h(version);
        h.tick({h.cell({5, -1, 5}, "stone"), h.cell(target, c.first)});
        h.tick();
        const auto before = h.engine->block_entity(level, target).value().value();
        const auto text = std::format("setblock {} {} {} {}", target.x, target.y, target.z, c.second);
        if (cart) {
            h.tick({h.cell({2, 0, 4}, "activator_rail[powered=true]"), h.cell({2, 0, 5}, "redstone_block")});
            h.run("summon command_block_minecart 2.5 0.0625 4.5 {Command:'" + text + "'}");
            for (int i = 0; i < 6; ++i) h.tick();
        } else if (c.always || h.bundle.protocol == 772) h.program(block, text);
        else h.tick({h.cell(block, "command_block{auto:1b,Command:'" + text + "'}")});
        const auto after = h.engine->block_entity(level, target);
        require(after && *after, "the block stays");
        const auto& now = **after;
        const bool same = before.treasure == now.treasure &&
            (before.spawner ? before.spawner->code() : 0) == (now.spawner ? now.spawner->code() : 0) && before.trial == now.trial;
        require(same != (c.always || h.bundle.protocol == 772), std::format("the data on {}, cart {}, same {}: {}", version, cart, same, c.second));
        for (int i = 0; i < 3; ++i) h.tick();
    }
}
} // namespace
} // namespace circuit::test::scene
