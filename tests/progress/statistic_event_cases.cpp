// SPDX-License-Identifier: AGPL-3.0-only
#include "../view/advancement_trial.hpp"
#include "../anvil/saved_world.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../../src/server/anvil_statistics.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

// Replay the exact player input, including any journal writes from the
// last turn. An independent session would choose its own wall clock.
void step(Host& h, const server::ServerData& data) {
    runtime::EngineOptions options;
    options.overworld_floor_y = -1;
    options.data = data.game;
    const auto before = h.engine->dump();
    const auto reference = oracle::oracle_engine_factory()(h.bundle, 7, options, &before);
    h.sessions.process(h.network, h.out, *h.engine);
    h.sessions.prepare_tick(*h.engine);
    const TickInput turn{h.engine->time(), h.queue.drain()};
    const auto replay = decode_tick_input(encode_tick_input(turn)).value();
    require(replay == turn, "the input log preserves the action");
    h.engine->advance(turn.commands);
    reference->advance(replay.commands);
    const auto image = [&](const runtime::Engine& engine) {
        return storage::encode_checkpoint({std::string(h.bundle.id), std::string(portal_rules), 7, engine.dump(), {}});
    };
    require(h.engine->events() == reference->events() &&
            std::ranges::equal(h.engine->criteria(), reference->criteria()) &&
            image(*h.engine) == image(*reference), "same events, criteria and checkpoint bytes");
    h.sessions.publish(*h.engine, h.out);
    h.out.flush();
}

std::vector<Bytes> request(Host& h) {
    h.input(h.play("client_command").varint(1).take());
    h.sessions.process(h.network, h.out, *h.engine);
    h.out.flush();
    return h.selected({h.packet("award_stats")});
}

// Exercise the counters as a group. This checks Circuit's event paths and
// their replay. The pig kill and generic damage also have scoreboard
// observations in both fixtures/commands/criteria conversations.
CIRCUIT_TEST("gameplay feeds all nine statistic categories and reports the counts to their owner") {
    using enum contracts::StatisticKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        auto host = full_host(version, data);
        auto& h = *host;
        h.join();
        h.tick();
        constexpr BlockPos rock{2, 0, 2};
        const auto wear = static_cast<std::uint16_t>(items::info(items::iron_pickaxe)->max_damage - 1);
        // The default peaceful host scales a creature's damage to zero.
        h.tick({SetDifficulty{2}, SetGameRule{"doImmediateRespawn", 0}, place(rock, blocks::stone()),
                SetPlayerSlot{player, hotbar_first, {items::iron_pickaxe, 1, wear}}});
        const auto act = [&](CommandBody body) {
            h.queue.admit(std::move(body)).value();
            step(h, *data);
        };
        const auto check = [&](StatisticKind kind, std::string_view name, int count) {
            const auto value = h.engine->player(player)->statistics.get(kind, name);
            require(value == count, std::format("{} {}: got {}, expected {}", std::to_underlying(kind), name, value, count));
        };
        act(PlayerBreak{player, rock, true});
        check(mined, "minecraft:stone", 1);
        check(broken, "minecraft:iron_pickaxe", 1);
        check(used, "minecraft:iron_pickaxe", 1);
        h.tick({SetPlayerSlot{player, 1, {items::oak_log, 1}}});
        const auto result = h.engine->player(player)->slots[0];
        require(result.item == items::oak_planks, "own grid output");
        check(crafted, "minecraft:oak_planks", 0);
        act(ContainerClick{player, {}, 0, 0, 1, false, {}, {}});
        check(crafted, "minecraft:oak_planks", result.count);
        h.tick({SetPlayerSlot{player, hotbar_first, {items::stick, 3}}});
        act(DropItem{player, hotbar_first, true, spawn, {}});
        check(dropped, "minecraft:stick", 3);
        check(custom, "minecraft:drop", 1);
        check(picked_up, "minecraft:stick", 0);
        for (int i = 0; i < 45; ++i) h.tick();
        check(picked_up, "minecraft:stick", 3);
        const auto command = [&](std::string_view text) {
            h.command(text);
            step(h, *data);
        };
        command("damage @s 5 minecraft:generic");
        check(custom, "minecraft:damage_taken", 50);
        command("summon pig ~ ~ ~2 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
        command("damage @e[type=pig,limit=1] 50 minecraft:player_attack by @s");
        check(killed, "minecraft:pig", 1);
        // The lethal mob attack in commands/dtypes2 follows a 25-tick
        // pause, with a single named source and no remaining hurt timer.
        for (int i = 0; i < 25; ++i) h.tick();
        command("summon zombie 7.5 0 3.5 {NoAI:1b,IsBaby:0b}");
        command("tag @n[type=zombie] add z");
        h.selected({});
        command("damage @s 1000 mob_attack by @e[tag=z,limit=1]");
        if (!h.engine->player(player)->avatar->living.dead) {
            std::string why;
            for (const auto& frame : h.selected({h.packet("system_chat")}))
                for (auto byte : frame)
                    if (auto c = static_cast<char>(byte); c >= ' ' && c <= '~') why += c;
            require(false, "no lethal mob attack: " + why);
        }
        check(killed_by, "minecraft:zombie", 1);
        check(custom, "minecraft:deaths", 1);
        const auto stats = h.engine->player(player)->statistics;
        require(request(h) == std::vector<Bytes>{h.wire.statistics(stats)}, "all counters on the first request");
        const auto json = server::anvil::players::write_statistics(stats, bundle).value();
        require(server::anvil::players::read_statistics(json, bundle) == stats, "same counters in the official format");
    }
}

CIRCUIT_TEST("throwing a crafting table result credits one craft and drops all four sticks") {
    using enum contracts::StatisticKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Trial t{full_host(version, data)};
        auto& h = *t.h;
        h.join();
        t.ticks(3);
        t.run("setblock 0 0 2 crafting_table");
        t.run("item replace entity @s weapon.mainhand with oak_planks 2");
        t.use(0, 0, 2, 2);
        constexpr BlockPos table{0, 0, 2};
        h.tick({ContainerClick{player, table, 37, 0, 0, false, {}, {}}});
        h.tick({ContainerClick{player, table, 2, 1, 0, false, {}, {}}});
        h.tick({ContainerClick{player, table, 5, 1, 0, false, {}, {}}});
        h.queue.admit(ContainerClick{player, table, 0, 0, 4, false, spawn, {}}).value();
        step(h, *data);
        const auto stats = h.engine->player(player)->statistics;
        require(stats.get(crafted, "minecraft:stick") == 1 && stats.get(dropped, "minecraft:stick") == 4 &&
                stats.get(custom, "minecraft:drop") == 1, "separate craft, item and throw counts");
    }
}

CIRCUIT_TEST("using a horn, equipping armor and filling a creative map each credit the original item") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto use = [&](std::uint16_t item, bool creative, bool kept) {
            Trial t{full_host(version, data)};
            auto& h = *t.h;
            h.join();
            t.ticks(3);
            if (creative) t.run("gamemode creative");
            h.tick({SetPlayerSlot{player, hotbar_first, {item, 1}}});
            h.tick();
            h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
            step(h, *data);
            const auto after = h.engine->player(player).value();
            const auto name = items::info(item)->name;
            require(after.statistics.get(StatisticKind::used, name) == 1, name);
            require(after.slots[hotbar_first] == (kept ? ItemStack{item, 1} : ItemStack{}), "held item after use");
        };
        use(items::goat_horn, false, true);
        use(items::iron_helmet, false, false);
        use(items::map, true, true);
    }
}

CIRCUIT_TEST("survival map use agrees with the official statistics and the oracle") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto world = saved_world::directory(std::string_view(version).substr(5));
        const std::string uuid = "83450b92-796c-35b3-8382-f4e4e7dac4dd";
        const auto saved = saved_world::load(world / "playerdata" / (uuid + ".dat"));
        const auto* mode = saved.find("playerGameType");
        require(mode && mode->integer() == 0, "survival player");
        std::ifstream file(world / "stats" / (uuid + ".json"));
        const std::string json{std::istreambuf_iterator<char>(file), {}};
        const auto recorded = server::anvil::players::read_statistics(json, bundle).value();
        auto host = full_host(version, data);
        auto& h = *host;
        h.join();
        h.tick();
        h.command("setblock 0 0 2 white_banner");
        h.tick({SetPlayerSlot{player, hotbar_first, {items::map, 1}}});
        h.tick();
        const auto before = h.engine->player(player)->statistics;
        using enum contracts::StatisticKind;
        require(before.group(used).empty() && request(h) == std::vector<Bytes>{h.wire.statistics(before)}, "private baseline");
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        step(h, *data);
        const auto filled = h.engine->player(player).value();
        require(filled.slots[hotbar_first].item == items::filled_map &&
                filled.statistics.get(used, "minecraft:map") == 1 &&
                !filled.statistics.get(used, "minecraft:filled_map"), "only the empty map was used");
        h.input(h.play("use_item_on").varint(0).position({0, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                    .boolean(false).boolean(false).varint(2).take());
        step(h, *data);
        const auto after = h.engine->player(player)->statistics;
        require(after.group(used) == recorded.group(used), "one new map and one banner pin");
        require(request(h) == std::vector<Bytes>{h.wire.statistics(after, before)} &&
                request(h) == std::vector<Bytes>{h.wire.statistics({})}, "the delta is reported once");
    }
}

} // namespace
} // namespace circuit::test::avatar
