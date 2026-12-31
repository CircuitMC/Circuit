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
    require(replay == turn, "map use survives the input log");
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
        const int message = h.packet("award_stats");
        const auto request = [&] {
            h.input(h.play("client_command").varint(1).take());
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            return h.selected({message});
        };
        const auto before = h.engine->player(player)->statistics;
        using enum contracts::StatisticKind;
        require(before.group(used).empty() && request() == std::vector<Bytes>{h.wire.statistics(before)}, "private baseline");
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
        require(request() == std::vector<Bytes>{h.wire.statistics(after, before)} &&
                request() == std::vector<Bytes>{h.wire.statistics({})}, "the delta is reported once");
    }
}

} // namespace
} // namespace circuit::test::avatar
