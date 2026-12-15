// SPDX-License-Identifier: AGPL-3.0-only
#include "../../../app/world.hpp"
#include "../../support/check.hpp"
#include "../../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <cstdlib>
#include <fstream>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr auto ns = "63f9ab5a-38ea-4024-b27d-e4754881f540";
constexpr auto level = DimensionId::overworld;

struct Temp {
    std::filesystem::path path;
    Temp() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-live-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary world");
        path = name;
    }
    ~Temp() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

WorldDump::Chunk saved_column(const WorldDump& d, ChunkPos pos) {
    const auto& chunks = d.overworld().chunks;
    const auto at = std::ranges::find(chunks, pos, &WorldDump::Chunk::pos);
    require(at != chunks.end(), "expected saved column");
    return *at;
}

CIRCUIT_TEST("server live columns replay old logs before upgrading both recovery generations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {12, 13, 14}) {
            Temp directory;
            auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
            c.version = version;
            c.world = directory.path;
            if (rules >= 13) c.set("entity-namespace", ns);
            if (rules == 14) c.set("player-rules", "true");
            const auto& b = c.bundle();
            const auto data = server::load_server_data(b, {}).value();
            storage::PosixFilesystem fs;
            std::uint64_t admission{};
            {
                World w(c, data, World::Open::play);
                w.commands().admit(ticket(1030, {}, 0)).value();
                w.advance();
                w.commands().admit(SpawnItem{{4.5, 1., 4.5}, {}, {items::stone, 1}}).value();
                w.advance();
                admission = w.commands().next_admission();
                w.save(1100);
            }
            {
                storage::WorldDirectory old(fs, c.world, c.version, std::string(b.rules->id), c.entity_namespace);
                auto checkpoint = old.recover().value().value().checkpoint;
                auto& metadata = checkpoint.extras.at("circuit:server");
                require(metadata.at(0) == std::byte{4} && metadata.back() == std::byte{1}, "new world uses live typed tickets");
                metadata.at(0) = std::byte{3};
                metadata.pop_back();
                old.checkpoint_columns(std::move(checkpoint)).value();
                old.append({3, {{admission, RemoveTicket{1030}}}}, true).value();
            }
            const auto manifest = fs.read_file(c.world / "manifest").value();
            WorldDump historic;
            {
                World replay(c, data, World::Open::existing);
                historic = replay.engine().dump();
                const auto col = saved_column(historic, {});
                require(historic.time == 3 && col.level == ChunkLevel::unloaded && col.saved_at == 4,
                        "old log retains immediate withdrawal and original save time");
            }
            require(fs.read_file(c.world / "manifest").value() == manifest, "read-only replay leaves the metadata unchanged");
            WorldDump held;
            {
                World resumed(c, data, World::Open::play);
                require(resumed.engine().dump() == historic, "upgrade follows full replay");
                resumed.commands().admit(ticket(1100, {}, 0)).value();
                resumed.advance();
                resumed.advance();
                resumed.advance();
                resumed.commands().admit(RemoveTicket{1100}).value();
                resumed.advance();
                held = resumed.engine().dump();
                require(held.time == 7 && saved_column(held, {}).level == ChunkLevel::border &&
                        held.overworld().entities.size() == 1 && held.overworld().entities.front().last_tick == 6, "next log uses the live policy");
            }
            // Lose the latest index after appending the first live log. The
            // fallback must replay that segment with the same lifecycle.
            std::filesystem::path newest;
            for (const auto& entry : std::filesystem::directory_iterator(c.world))
                if (entry.path().filename().string().starts_with("gen-")) newest = std::max(newest, entry.path());
            require(!newest.empty(), "published a column generation");
            std::ofstream(newest, std::ios::binary | std::ios::trunc) << "damaged";
            {
                World fallback(c, data, World::Open::play);
                require(fallback.engine().dump() == held, "fallback reaches exactly the same live border");
                fallback.advance();
                require(saved_column(fallback.engine().dump(), {}).saved_at == 8, "the border expires once");
            }
            World replay(c, data, World::Open::existing);
            require(saved_column(replay.engine().dump(), {}).saved_at == 8, "expiry survives recovery");
        }
    }
}

CIRCUIT_TEST("server live columns preserve distinct pending delays when saved at withdrawal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = version;
        c.world = directory.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump held;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(ticket(1030, {}, 0)).value();
            w.commands().admit(ticket(1031, {6, 0}, 0)).value();
            w.advance();
            for (int x : {4, 100}) w.commands().admit(place({x, 1, 4}, blocks::repeater(Direction::east, 4))).value();
            w.commands().admit(SpawnItem{{8.5, 1., 4.5}, {}, {items::stone, 1}}).value();
            w.advance();
            for (int x : {3, 99}) w.commands().admit(place({x, 1, 4}, blocks::redstone_block())).value();
            w.advance();
            w.commands().admit(RemoveTicket{1030}).value();
            w.commands().admit(RemoveTicket{1031}).value();
            w.advance();
            held = w.engine().dump();
            require(saved_column(held, {}).level == ChunkLevel::border && saved_column(held, {6, 0}).saved_at == 4 &&
                    held.overworld().ticks.size() == 2, "one border, one immediate unload and two pending ticks");
            w.save(1100);
        }
        World restored(c, data, World::Open::play);
        require(restored.engine().dump() == held, "checkpoint restores the unowned temporary border");
        restored.advance();
        require(saved_column(restored.engine().dump(), {}).saved_at == 5, "held column actually unloads a tick later");
        restored.advance();
        restored.advance();
        restored.commands().admit(ticket(1100, {}, 0)).value();
        restored.commands().admit(ticket(1101, {6, 0}, 0)).value();
        for (Tick tick = 8; tick <= 14; ++tick) {
            restored.advance();
            require(restored.engine().block(level, {4, 1, 4}) == blocks::repeater(Direction::east, 4, tick >= 13) &&
                    restored.engine().block(level, {100, 1, 4}) == blocks::repeater(Direction::east, 4, tick >= 14),
                    "held and immediate unload resume at different times");
        }
    }
}

void old_server_world(const app::Config& c, int version, std::uint32_t old_id) {
    const auto& b = c.bundle();
    storage::PosixFilesystem fs;
    storage::WorldDirectory old(fs, c.world, c.version, std::string(b.rules->id));
    WorldDump initial;
    initial.next_entity_id = 1;
    initial.game_rules["spawnChunkRadius"] = 0;
    protocol::Writer writer;
    writer.varint(version).i32(0).i32(0).i32(0).i32(0).i64(1).i32(1020);
    if (version >= 2) writer.string("none", 64);
    old.checkpoint({c.version, std::string(b.rules->id), c.seed, initial, {{"circuit:server", writer.take()}}}).value();
    Admissions input;
    old.append({1, input({ticket(old_id, {}, 0)})}, true).value();
}

CIRCUIT_TEST("server live upgrade retains pending cleanup across restarts before the first live tick") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int version : {1, 2}) {
            Temp temp;
            app::Config c;
            c.version = game;
            c.world = temp.path;
            const auto data = server::load_server_data(c.bundle(), {}).value();
            old_server_world(c, version, 1004);
            {
                World upgraded(c, data, World::Open::play);
                require(upgraded.engine().dump().tickets.size() == 1, "startup cleanup is queued");
            }
            {
                World restarted(c, data, World::Open::play);
                restarted.commands().admit(ticket(1090, {7, 0}, 0)).value();
                restarted.advance();
                const auto after = restarted.engine().dump();
                require(after.tickets.size() == 1 && after.tickets.front().id == 1090,
                        "remove the old untyped ticket and retain the newly admitted forced ticket");
            }
            World resumed(c, data, World::Open::play);
            resumed.advance();
            const auto state = resumed.engine().dump();
            require(state.tickets.size() == 1 && state.tickets.front().id == 1090, "replay consumes cleanup only once");
        }
    }
}

CIRCUIT_TEST("server live upgrade validates the recovered ticket counter before publishing metadata") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        old_server_world(c, 3, INT32_MAX);
        storage::PosixFilesystem fs;
        const auto manifest = fs.read_file(c.world / "manifest").value();
        bool refused = false;
        try { World w(c, data, World::Open::play); } catch (const std::overflow_error&) { refused = true; }
        require(refused && fs.read_file(c.world / "manifest").value() == manifest,
                "exhausted ticket space cannot upgrade the old manifest");
        World existing(c, data, World::Open::existing);
        const auto state = existing.engine().dump();
        require(state.time == 1 && state.tickets.size() == 1 && state.tickets.front().id == INT32_MAX,
                "old log remains readable after a refused upgrade");
    }
}

CIRCUIT_TEST("server live ticket metadata rejects missing and malformed cleanup markers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (bool truncate : {true, false}) {
            Temp temp;
            app::Config c;
            c.version = game;
            c.world = temp.path;
            const auto& b = c.bundle();
            const auto data = server::load_server_data(b, {}).value();
            { World w(c, data, World::Open::play); }
            storage::PosixFilesystem fs;
            {
                storage::WorldDirectory directory(fs, c.world, c.version, std::string(b.rules->id));
                auto saved = directory.recover().value().value().checkpoint;
                auto& metadata = saved.extras.at("circuit:server");
                if (truncate) metadata.pop_back();
                else metadata.back() = std::byte{2};
                directory.checkpoint_columns(std::move(saved)).value();
            }
            const auto before = fs.read_file(c.world / "manifest").value();
            bool refused = false;
            try { World invalid(c, data, World::Open::play); } catch (const std::runtime_error&) { refused = true; }
            require(refused && fs.read_file(c.world / "manifest").value() == before, "bad cleanup marker cannot start or save");
        }
    }
}
} // namespace
