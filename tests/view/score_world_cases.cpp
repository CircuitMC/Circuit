// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/console.hpp"
#include "../../app/world.hpp"
#include "avatar_fixture.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;

struct TemporaryScoreWorld {
    std::filesystem::path path;
    TemporaryScoreWorld() {
        auto name = (std::filesystem::temp_directory_path() / "score-resume-XXXXXX").string();
        require(::mkdtemp(name.data()), "create the test world");
        path = name;
    }
    ~TemporaryScoreWorld() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    auto files() const {
        std::map<std::string, std::string> result;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(path))
            if (entry.is_regular_file()) {
                std::ifstream in(entry.path(), std::ios::binary);
                require(in.good(), "read back a score file");
                result.emplace(entry.path().lexically_relative(path).string(),
                               std::string(std::istreambuf_iterator<char>(in), {}));
            }
        return result;
    }
};

struct ScoreConsole {
    World& world;
    std::vector<std::string> replies;
    MemoryNetwork network;
    MemoryOutbox out{network};
    view::Sessions sessions;
    ScoreConsole(World& w, const app::Config& cfg)
        : world(w), sessions(cfg.bundle(), [&] {
              view::Sessions::Config options{2, 2, 1, 64, w.next_ticket(), avatar::start};
              options.console_reply = [&](auto line) { replies.emplace_back(line); };
              return options;
          }(), w.commands()) {
        sessions.restore(w.session_state());
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, out);
    }
    void issue(std::string line) {
        int pair[2];
        require(::pipe(pair) == 0, "open request pipe");
        app::Console console(pair[0]);
        line += '\n';
        require(::write(pair[1], line.data(), line.size()) == static_cast<ssize_t>(line.size()), "post line");
        auto command = console.next();
        ::close(pair[1]);
        ::close(pair[0]);
        require(command && command->kind == app::ConsoleCommand::scoreboard && !command->clock(), "dedicated request");
        sessions.console_score(command->text, out);
    }
    void publish() {
        sessions.publish(world.read_engine(), out);
        out.flush();
    }
    void group(std::size_t n) {
        auto value = world.apply_frozen(sessions.next_ticket());
        require(value && value->admitted.size() == n && value->receipt.scores.size() == n, "exact receipt");
        sessions.commit_prefix(value->admitted, value->receipt);
        publish();
    }
};

CIRCUIT_TEST("frozen console scores replay exactly once across open groups and a shutdown save") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (bool compact : {false, true}) {
            auto config = app::parse_config("player-rules=v15\nentity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
                                            "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=20\n");
            config.version = game;
            config.omit_pristine_columns = compact;
            require(config.bundle().rules->id == portal_rules && !config.allow_local_commands, "v15 dedicated mode");
            const auto data = server::load_server_data(config.bundle(), {}).value();
            // First prefix, second prefix, uncommitted tail, completed tick, shutdown.
            for (int cut = 0; cut != 5; ++cut) {
                TemporaryScoreWorld dir;
                config.world = dir.path;
                std::uint64_t next{};
                {
                    World running(config, data, World::Open::play);
                    running.advance();
                    running.save(running.next_ticket());
                    require(!running.pending_commands() && !dir.files().at("manifest").contains("wal19 "),
                            "plain initial log");
                    ScoreConsole host(running, config);
                    host.issue("/scoreboard objectives add A dummy");
                    host.issue("scoreboard players set Alice A 3");
                    host.issue("scoreboard players get Alice A");
                    require(host.replies.empty() && running.pending_commands() == 2,
                            "queries are pending without admissions");
                    host.group(2);
                    require(host.replies.size() == 3 && host.replies.back() == "Alice has 3 [A]",
                            "trusted ordered result");
                    require(running.engine().time() == 1 && running.has_open_tick() &&
                                running.read_engine().score_snapshot().empty() &&
                                dir.files().at("manifest").contains("wal19 "),
                            "frozen state, genuine prefix log, previous snapshot");
                    if (cut > 0) {
                        host.issue("scoreboard players add Alice A 4");
                        host.issue("scoreboard players get Alice A");
                        host.group(1);
                        require(host.replies.size() == 5 && host.replies.back() == "Alice has 7 [A]", "next prefix");
                        host.publish();
                        require(host.replies.size() == 5, "no replay on idle");
                    }
                    next = running.commands().next_admission();
                    // The check of the last save ends in the background and lets go of old files.
                    running.finish_check();
                    const auto before = dir.files();
                    host.issue("scoreboard players get Alice A");
                    require(host.replies.back() == (cut ? "Alice has 7 [A]" : "Alice has 3 [A]") &&
                                next == running.commands().next_admission() && dir.files() == before,
                            "queries have no log effect");
                    // Feed the same read through the authorized execute planner.
                    // The reader intentionally still exposes the older board.
                    // An explicit read must be handed to the HUD, never evaluated here.
                    const auto bundle = config.bundle();
                    const auto fingerprint = data.fingerprint();
                    const auto published = server::Scoreboard::restore(running.read_engine().score_snapshot().image()).value();
                    const std::map<std::string, std::int32_t> rules;
                    const server::CommandSource source{{}, bundle, fingerprint, rules, running.read_engine(), 0, {},
                                                        false, DimensionId::overworld, &published, {true, "Alice"}};
                    const auto prior = running.pending_commands();
                    const auto lookup = data.functions.execute("execute run scoreboard players get @s A", source,
                                                                 running.commands());
                    require(lookup && lookup->query && !lookup->last_read && !lookup->admissions &&
                                lookup->query->kind == server::ScoreQuery::get && lookup->query->holder == "Alice" &&
                                lookup->query->objective == "A" && prior == running.pending_commands() &&
                                next == running.commands().next_admission() && dir.files() == before,
                            "executed reads cannot change the frozen prefix, checkpoint or WAL");
                    if (cut >= 2) {
                        running.commands().admit(SetDayTime{78}).value();
                        host.issue("scoreboard players remove Alice A 2");
                        host.issue("scoreboard players get Alice A");
                        const auto count = host.replies.size();
                        require(!running.apply_frozen(running.next_ticket()),
                                "unsupported root holds all subsequent writes");
                        host.publish();
                        require(host.replies.size() == count && dir.files() == before,
                                "unsupported tail has no durable or visible effect");
                        if (cut >= 3) {
                            next = running.commands().next_admission();
                            running.advance();
                            host.publish();
                            require(host.replies.size() == count + 2 && host.replies.back() == "Alice has 5 [A]" &&
                                        !running.has_open_tick() && running.engine().time() == 2,
                                    "tail executes once on the regular tick");
                            if (cut == 4) running.save(running.next_ticket(), World::SavePoint::shutdown);
                        }
                    }
                }
                const auto files = dir.files();
                for (int attempt = 0; attempt < 2; ++attempt) {
                    World cold(config, data, World::Open::existing);
                    require(cold.engine().time() == 2 && cold.commands().next_admission() == next &&
                                !cold.has_open_tick() && !cold.pending_commands(),
                            "stable recovered boundary and queue");
                    const int value = cut == 0 ? 3 : cut < 3 ? 7 : 5;
                    require(Scoreboard::restore(cold.engine().score_snapshot().image())->get({"Alice", "A"}) == value,
                            "correct recovered score");
                    ScoreConsole consumer(cold, config);
                    consumer.issue("scoreboard players get Alice A");
                    require(consumer.replies ==
                                    std::vector<std::string>{"Alice has " + std::to_string(value) + " [A]"} &&
                                files == dir.files(),
                            "cold session sees the durable score without rewriting history");
                }
            }
        }
    }
}
} // namespace
