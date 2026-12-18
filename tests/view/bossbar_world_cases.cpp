// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "avatar_fixture.hpp"
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
using Mutation = contracts::BossMutation;

struct TemporaryHudWorld {
    std::filesystem::path path;
    TemporaryHudWorld() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-hud-XXXXXX").string();
        require(::mkdtemp(name.data()), "create HUD world");
        path = name;
    }
    ~TemporaryHudWorld() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

CIRCUIT_TEST("mixed frozen score and boss bar commands survive a deferred tail and shutdown save") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        TemporaryHudWorld dir;
        auto config = app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                        "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=20\n");
        config.version = game;
        config.world = dir.path;
        config.omit_pristine_columns = true;
        const auto data = server::load_server_data(config.bundle(), {}).value();
        std::uint64_t next{};
        const std::vector<contracts::PlayerKey> members{{0, 2}, {7, 1}};
        {
            World world(config, data, World::Open::play);
            world.advance();
            world.save(world.next_ticket());
            MemoryNetwork network;
            MemoryOutbox out(network);
            std::vector<std::string> replies;
            view::Sessions::Config options{2, 2, 1, 64, world.next_ticket(), avatar::start};
            options.console_reply = [&](auto line) { replies.emplace_back(line); };
            view::Sessions sessions(config.bundle(), options, world.commands());
            sessions.restore(world.session_state());
            sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, out);
            const auto publish = [&] {
                sessions.publish(world.read_engine(), out);
                out.flush();
            };
            const auto commit = [&] {
                auto group = world.apply_frozen(sessions.next_ticket());
                require(group && group->admitted.size() == 3 && group->receipt.scores.size() == 1 &&
                            group->receipt.bossbars.size() == 2,
                        "three ordered receipts");
                sessions.commit_prefix(group->admitted, group->receipt);
                publish();
                require(world.has_open_tick() && world.engine().time() == 1 &&
                            world.read_engine().score_snapshot().empty() && world.read_engine().boss_snapshot().empty(),
                        "the closed baseline stays readable during the open tick");
            };
            world.commands().admit(Mutation{"z:clock", Mutation::Create{{"Timer"}}}).value();
            sessions.console_score("scoreboard objectives add Count dummy", out);
            world.commands().admit(Mutation{"z:clock", Mutation::Players{members}}).value();
            commit();
            require(replies.size() == 1, "no console replies to ownerless bar changes");
            sessions.console_score("scoreboard players set Alice Count 5", out);
            world.commands().admit(Mutation{"z:clock", Mutation::Value{72}}).value();
            world.commands().admit(Mutation{"z:clock", Mutation::Value{72}}).value();
            commit();
            publish();
            require(replies.size() == 2, "a repeated publication sends no second reply");

            world.commands().admit(SetDayTime{78}).value();
            world.commands().admit(Mutation{"z:clock", Mutation::Visible{false}}).value();
            require(!world.apply_frozen(sessions.next_ticket()), "an unrelated command defers the entire tail");
            world.advance();
            publish();
            require(!world.has_open_tick() && replies.size() == 2, "no duplicate at close");
            next = world.commands().next_admission();
            world.save(sessions.next_ticket(), World::SavePoint::shutdown);
        }
        World restored(config, data, World::Open::existing);
        const auto bars = restored.engine().boss_snapshot();
        const auto board = Scoreboard::restore(restored.engine().score_snapshot().image());
        require(restored.engine().time() == 2 && restored.commands().next_admission() == next &&
                    !restored.pending_commands() && !restored.has_open_tick() && bars.image().entries.size() == 1,
                "one closed tick and a durable admission watermark");
        const auto& [key, bar] = bars.image().entries.front();
        require(key == "z:clock" && bar.value == 72 && !bar.visible && bar.players == members &&
                    board && board->get({"Alice", "Count"}) == 5,
                "hidden membership, value and score survive the same save");
    }
}
} // namespace
