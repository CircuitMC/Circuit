// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_command.hpp"
#include "../../src/server/score_projection.hpp"
#include "../../src/server/anvil_scores.hpp"
#include <circuit/contracts/replay.hpp>

namespace {
using namespace circuit;
using namespace circuit::server;
using test::require;

CIRCUIT_TEST("trigger activation is single-use and survives native and checkpoint images") {
    for (int protocol : {769, 772}) {
        Scoreboard board;
        ScoreProjection projection(protocol, {});
        ScoreSource source{true, "alice"};
        source.protocol = protocol;
        std::uint64_t sequence{};
        const auto run = [&](std::string_view command, std::optional<int> expected, int tag) {
            auto parsed = parse_score_command(command, source);
            require(parsed && std::holds_alternative<contracts::ScoreMutation>(*parsed), "typed command");
            auto& mutation = std::get<contracts::ScoreMutation>(*parsed);
            contracts::TickInput input{1, {{++sequence, mutation, contracts::DimensionId::overworld}}};
            auto bytes = contracts::encode_tick_input(input);
            require(bytes.at(20) == static_cast<std::byte>(tag) && contracts::decode_tick_input(bytes) == input,
                    "score extensions do not change the old dummy tag");
            auto outcome = board.apply(mutation);
            require(expected ? outcome == *expected : !outcome, "observed command result");
            std::vector<circuit::protocol::Bytes> packets;
            projection.commit({sequence, mutation, outcome}, [&](auto frame) { packets.push_back(std::move(frame)); });
            require(projection.board() == board, "presentation agrees including locks and style");
            return packets;
        };
        run("scoreboard objectives add clicks trigger", 1, 213);
        run("scoreboard objectives add hp health", 2, 213);
        run("scoreboard objectives add quota dummy", 3, 71);
        run("scoreboard objectives add deaths deathCount", 4, 213);
        run("scoreboard objectives add jumps minecraft.custom:minecraft.jump", 5, 213);
        run("scoreboard players set alice jumps 12", 12, 71);
        run("scoreboard players set alice hp 1", {}, 71);
        run("scoreboard players operation alice hp = alice jumps", {}, 71);
        run("trigger clicks", {}, 214);
        run("scoreboard objectives setdisplay list clicks", 1, 71);
        require(run("scoreboard players enable alice clicks", 1, 214).size() == 1, "first unlock publishes zero");
        require(run("scoreboard players enable alice clicks", {}, 214).empty(), "already enabled");
        run("scoreboard players set alice clicks 4", 4, 71);
        run("trigger clicks add 3", 7, 214);
        run("trigger clicks set 1", {}, 214);
        require(run("scoreboard players enable alice clicks", 1, 214).empty(), "unlock leaves score unchanged");
        run("scoreboard objectives setdisplay sidebar quota", 1, 71);
        run("scoreboard objectives modify quota displayautoupdate true", 0, 214);
        run("scoreboard objectives modify quota numberformat blank", 0, 214);
        run("scoreboard players display name bob quota \"BB\"", 1, 214);
        require(run("scoreboard players display name bob quota \"BB\"", 1, 214).empty(), "no duplicate label packet");
        auto fixed = run("scoreboard players display numberformat bob quota fixed \"Fixed\"", 1, 214);
        require(fixed.size() == 1 && fixed.front().size() == 28, "fixed text follows the display name");
        run(R"(scoreboard players display numberformat alice quota styled {"bold":true})", 1, 214);
        require(board.bind_display({"alice", "quota"}, {1, 2}), "online name");
        auto data = anvil::score_data::write_board(board.image(), protocol == 772);
        auto loaded = anvil::score_data::read_board(data, protocol == 772);
        require(loaded.has_value(), "both native component formats");
        auto copy = Scoreboard::restore(loaded->image());
        require(copy && copy->objectives() == board.objectives() && copy->slots() == board.slots(),
                "criteria, settings, unlocked trigger, style, identity and score values");
        const auto use = run_score_command(*copy, "trigger clicks set -2", source);
        require(use && use->result == -2 &&
                !run_score_command(*copy, "trigger clicks", source), "first use locks even after restoring");
        auto bad = board.image();
        bad.objectives.front().settings.rows["unknown"].enabled = true;
        require(!Scoreboard::restore(bad), "metadata must name a real score");
    }
}
} // namespace
