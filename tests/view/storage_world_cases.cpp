// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "avatar_fixture.hpp"
#include <cstdlib>
#include <filesystem>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;

struct StorageWorld {
    std::filesystem::path path;
    StorageWorld() {
        auto name = (std::filesystem::temp_directory_path() / "command-storage-XXXXXX").string();
        require(::mkdtemp(name.data()), "create storage world");
        path = name;
    }
    ~StorageWorld() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

CIRCUIT_TEST("command storage enters the frozen world log alongside scores and boss bars across shutdown cuts") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto config = app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                       "seed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=20\n");
        config.version = game;
        const auto data = server::load_server_data(config.bundle(), {}).value();
        for (int cut = 0; cut < 3; ++cut) {
            StorageWorld folder;
            config.world = folder.path;
            config.omit_pristine_columns = cut != 0;
            const auto value = [](int n) {
                protocol::Writer out;
                out.u8(10).u8(3).u16(1).u8('n').i32(n).u8(0);
                return contracts::StorageValue::read(out.bytes()).value();
            };
            const contracts::CommandStorage first{"demo:one", value(7)}, second{"demo:one", value(9)};
            std::uint64_t next{};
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
                world.commands().admit(first).value();
                sessions.console_score("scoreboard objectives add Count dummy", out);
                world.commands().admit(BossMutation{"demo:clock", BossMutation::Create{{"Timer"}}}).value();
                const auto commit = [&](int count) {
                    const auto applied = world.apply_frozen(sessions.next_ticket());
                    require(applied && std::cmp_equal(applied->admitted.size(), count) &&
                            applied->receipt.command_storage.size() == 1 &&
                            applied->receipt.command_storage.front().result.has_value(), "complete frozen receipt");
                    sessions.commit_prefix(applied->admitted, applied->receipt);
                    sessions.publish(world.read_engine(), out);
                    out.flush();
                    require(world.engine().time() == 1 && world.read_engine().storage_snapshot().empty() &&
                            replies.size() == 1, "the closed baseline and console response stay independent");
                };
                commit(3);
                if (cut) {
                    world.commands().admit(second).value();
                    commit(1);
                }
                next = world.commands().next_admission();
                if (cut == 2) {
                    world.advance();
                    sessions.publish(world.engine(), out);
                    world.save(sessions.next_ticket(), World::SavePoint::shutdown);
                }
            }
            for (int attempt = 0; attempt < 2; ++attempt) {
                World cold(config, data, World::Open::existing);
                require(cold.engine().time() == 2 && cold.commands().next_admission() == next &&
                        !cold.has_open_tick() && !cold.pending_commands(), "one recovered command phase");
                require(cold.engine().storage_snapshot().image() == gameplay::CommandStore::Image{cut ? second : first} &&
                        !cold.engine().score_snapshot().empty() && !cold.engine().boss_snapshot().empty(),
                        "recover the final assignment and both independent global writes");
            }
        }
    }
}
} // namespace
