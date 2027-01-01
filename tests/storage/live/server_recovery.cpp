// SPDX-License-Identifier: AGPL-3.0-only
#include "../../../app/world.hpp"
#include "../../../src/server/arrow_effects.hpp"
#include "../../../src/server/anvil_density.hpp"
#include "../../../src/server/density_preset.hpp"
#include "../../../src/storage/columns.hpp"
#include "../../support/check.hpp"
#include "../../support/density_pack.hpp"
#include "../../support/spatial_jigsaw.hpp"
#include "../../support/structure_fixture.hpp"
#include "../../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <chrono>
#include <cstdlib>
#include <bit>
#include <format>
#include <limits>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <unistd.h>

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

void damage_latest_generation(const std::filesystem::path& world) {
    std::filesystem::path newest;
    for (const auto& entry : std::filesystem::directory_iterator(world))
        if (entry.path().filename().string().starts_with("gen-")) newest = std::max(newest, entry.path());
    require(!newest.empty(), "published a column generation");
    std::ofstream output(newest, std::ios::binary | std::ios::trunc);
    output << "damaged";
    output.close();
    require(output.good(), "damaged the newest generation");
}

WorldDump::Chunk saved_column(const WorldDump& d, ChunkPos pos) {
    const auto& chunks = d.overworld().chunks;
    const auto at = std::ranges::find(chunks, pos, &WorldDump::Chunk::pos);
    require(at != chunks.end(), "expected saved column");
    return *at;
}

CIRCUIT_TEST("server restores drops awaiting first load from WAL and both column generations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {12, 13, 14}) {
            Temp directory;
            auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
            c.version = version;
            c.world = directory.path;
            if (rules >= 13) c.set("entity-namespace", ns);
            if (rules == 14) c.set("player-rules", "true");
            const auto& bundle = c.bundle();
            const auto data = server::load_server_data(bundle, {}).value();
            constexpr ChunkKey destination{level, {3, 0}};
            WorldDump pending;
            {
                // Use the world command queue directly to put the pumpkin at
                // the last block of the loaded ring, without a player ticket.
                World w(c, data, World::Open::play);
                constexpr PlayerKey alex{4, 2};
                constexpr BlockPos pos{47, 1, 0};
                constexpr auto east = Direction::east;
                const auto gourd = registry::find_block(bundle.schema.content_release, "pumpkin");
                const auto pumpkin = BlockState::registered(registry::state_of(*gourd, {}).value());
                w.commands().admit(ticket(1000, {}, 0)).value();
                w.commands().admit(PlayerPresence{alex, {45., 1., .5}}).value();
                if (rules == 14) w.commands().admit(PlayerMode{alex, 1}).value();
                w.advance();
                w.save(1100);
                w.commands().admit(SetPlayerSlot{alex, 36, {items::shears, 1}}).value();
                w.commands().admit(place(pos, pumpkin)).value();
                w.commands().admit(PlayerUse{alex, 36, pos, east, east, east, false, false, 1, 3}).value();
                w.advance();
                pending = w.engine().dump();
                require(pending.overworld().entities.size() == 1 && pending.overworld().entities.front().position.x > 48 &&
                        !w.engine().column(destination), "the log contains a drop in a missing column");
            }
            {
                World replay(c, data, World::Open::existing);
                require(replay.engine().dump() == pending, "WAL alone reproduces the waiting drop");
            }
            const auto& drop = pending.overworld().entities.front();
            {
                World resumed(c, data, World::Open::play);
                require(resumed.engine().dump() == pending && resumed.next_ticket() == 1100, "startup checkpoints the replay");
                resumed.save(1100);
            }
            {
                World saved(c, data, World::Open::existing);
                require(saved.engine().dump() == pending && !saved.engine().column(destination), "no column synthesized on save");
                require(saved.entity_occupied({drop.uuid.high, drop.uuid.low}) == (rules >= 13),
                        "persistent IDs remain reserved while the destination is missing");
            }
            damage_latest_generation(c.world);
            WorldDump attached;
            {
                World fallback(c, data, World::Open::play);
                require(fallback.engine().dump() == pending, "previous generation retains the same drop");
                fallback.commands().admit(ticket(1100, destination.pos, 0)).value();
                fallback.advance();
                attached = fallback.engine().dump();
                const auto& entities = attached.overworld().entities;
                const auto column = fallback.engine().column(destination);
                require(entities.size() == 1 && entities.front().id == drop.id && entities.front().uuid == drop.uuid &&
                        column && column->entities.size() == 1, "destination owns the original drop once");
                fallback.save(1101, World::SavePoint::shutdown);
            }
            World saved(c, data, World::Open::existing);
            require(saved.engine().dump() == attached && saved.next_ticket() == 1101, "attached drop survives another restart");
        }
    }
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
            damage_latest_generation(c.world);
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
                require(upgraded.session_state().tickets.empty(), "untyped tickets stay out of the session view");
            }
            {
                World restarted(c, data, World::Open::play);
                require(restarted.session_state().tickets.empty(), "pending untyped cleanup survives the early restart");
                restarted.commands().admit(ticket(1090, {7, 0}, 0)).value();
                restarted.advance();
                const auto after = restarted.engine().dump();
                require(after.tickets.size() == 1 && after.tickets.front().id == 1090,
                        "remove the old untyped ticket and retain the newly admitted forced ticket");
            }
            World resumed(c, data, World::Open::play);
            require(resumed.session_state().tickets == resumed.engine().dump().tickets && resumed.next_ticket() == 1091,
                    "replayed cleanup makes later forced tickets visible to sessions");
            resumed.advance();
            const auto state = resumed.engine().dump();
            require(state.tickets.size() == 1 && state.tickets.front().id == 1090, "replay consumes cleanup only once");
        }
    }
}

CIRCUIT_TEST("server session startup restores only durable typed tickets after journal additions and removals") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("log-sync-ticks=1\n");
        c.version = game;
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr auto nether = DimensionId::the_nether;
        old_server_world(c, 3, 1040);
        const std::vector<Ticket> original{{1040, {}, 0, TicketType::forced, 31, 0, level}};
        WorldDump before_crash;
        {
            World w(c, data, World::Open::play);
            require(w.session_state().tickets == original && w.next_ticket() == 1041,
                    "version three retains typed tickets and advances the allocator");
            w.commands().admit(ticket(1030, {}, 0), nether).value();
            w.commands().admit(AddTicket{1031, {}, 0, TicketType::portal, 30, 300}).value();
            w.advance();
            w.save(w.next_ticket());

            // Only the journal knows about this replacement. The old spawn
            // slot and the client tickets must be free after startup cleanup.
            w.commands().admit(RemoveTicket{1040}).value();
            w.commands().admit(ticket(1090, {}, 0)).value();
            w.commands().admit(ticket(1, {-1, 0}, 0)).value();
            w.commands().admit(AddTicket{1091, {}, 0, TicketType::player_loading, 31}).value();
            w.commands().admit(AddTicket{1092, {}, 0, TicketType::start, 33}).value();
            w.advance();
            before_crash = w.engine().dump();
            require(before_crash.tickets.size() == 6, "journal batch applied before the stop without a checkpoint");
        }
        World w(c, data, World::Open::play);
        require(w.engine().dump() == before_crash, "startup leaves full replay state in the engine until the first tick");
        auto expected = before_crash;
        expected.tickets = {{1030, {}, 0, TicketType::forced, 31, 0, nether},
                            {1031, {}, 0, TicketType::portal, 30, 302, level},
                            {1090, {}, 0, TicketType::forced, 31, 0, level}};
        require(w.session_state() == expected && w.next_ticket() == 1091,
                "the startup view keeps other dimensions and portal expiry but excludes retired IDs");
        require(w.engine().dump() == before_crash, "preparing session state cannot mutate the engine");
        w.commands().admit(ticket(w.next_ticket(), {1, 0}, 0)).value();
        w.advance();
        expected.tickets.push_back({1091, {1, 0}, 0, TicketType::forced, 31, 0, level});
        require(w.engine().dump().tickets == expected.tickets, "the first tick retires the old ID before its reuse");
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

// The old CLI wrote Anvil Time + t into each scheduled tick. It left the
// import columns at generation zero with no saved clock and never called
// World::initialize. Recreate those fields independently of today's importer.
storage::Checkpoint anvil_checkpoint(const app::Config& c, Tick time = 100, int version = 3,
                                     std::int64_t admission = 1, std::int32_t ticket_id = 1000,
                                     std::optional<BlockPos> spawn = {}) {
    WorldDump state;
    state.time = time;
    state.next_entity_id = 1;
    state.entity_namespace = c.entity_namespace;
    state.game_rules["spawnChunkRadius"] = 0;
    state.difficulty = c.difficulty;
    auto& l = state.level(level);
    const BlockPos source{2, 1, 2}, repeater{18, 1, 2};
    l.chunks = {{{}, 0, ChunkLevel::unloaded}, {{1, 0}, 0, ChunkLevel::unloaded}};
    l.blocks = {{source, blocks::water_source().raw()}, {repeater, blocks::repeater(Direction::east, 4).raw()}};
    l.next_suborder = 2;
    l.ticks = {{TickList::block, {repeater, BlockType::repeater, time + 7, -1, 1}},
               {TickList::fluid, {source, BlockType::water, time + 5, 0, 0}}};
    protocol::Writer metadata;
    const auto pos = spawn.value_or(BlockPos{0, c.floor_y, 0});
    metadata.varint(version).i32(c.floor_y).i32(pos.x).i32(pos.y).i32(pos.z).i64(admission).i32(ticket_id).string("none", 64);
    if (version == 4) metadata.boolean(true);
    return {c.version, std::string(c.bundle().rules->id), c.seed, std::move(state), {{"circuit:server", metadata.take()}}};
}

void write_snapshot(const app::Config& c, storage::Checkpoint snapshot, bool logged = false) {
    storage::PosixFilesystem fs;
    storage::WorldDirectory old(fs, c.world, c.version, snapshot.rules_id, c.entity_namespace);
    const auto next = snapshot.state.time + 1;
    old.checkpoint_columns(std::move(snapshot)).value();
    if (logged) old.append({next, {}}, true).value();
}

void check_delays(const WorldDump& state, Tick clock) {
    const auto& ticks = state.overworld().ticks;
    require(ticks.size() == 2 && ticks[0].list == TickList::block && ticks[1].list == TickList::fluid, "two pending ticks");
    require(ticks[1].tick.due == clock + 5,
            std::format("expected fluid delay 5, got {}", ticks[1].tick.due - clock));
    require(ticks[0].tick.due == clock + 7 && ticks[0].tick.priority == -1, "preserve block delay and priority");
}

CIRCUIT_TEST("server legacy Anvil export restores the unstarted import clock in memory only") {
    Temp temp;
    app::Config c;
    c.world = temp.path / "world";
    const auto data = server::load_server_data(c.bundle(), {}).value();
    write_snapshot(c, anvil_checkpoint(c));
    storage::PosixFilesystem fs;
    const auto manifest = fs.read_file(c.world / "manifest").value();
    const auto output = temp.path / "export";
    {
        World reader(c, data, World::Open::existing);
        require(reader.export_to(output).scheduled_ticks == 2, "export both ticks");
    }
    require(fs.read_file(c.world / "manifest").value() == manifest, "an export cannot upgrade the manifest");
    const auto read = server::anvil::import_world(output, c.bundle()).value();
    require(read.report.time == 100, "preserve Anvil Time");
    check_delays(read.state, read.report.time);
}

CIRCUIT_TEST("server legacy Anvil first start upgrades both clocks before the first column load") {
    for (int rules : {12, 13, 14}) {
        Temp temp;
        app::Config c;
        c.world = temp.path;
        if (rules >= 13) c.set("entity-namespace", ns);
        if (rules == 14) c.set("player-rules", "true");
        const auto data = server::load_server_data(c.bundle(), {}).value();
        write_snapshot(c, anvil_checkpoint(c));
        { World upgraded(c, data, World::Open::play); }
        {
            storage::PosixFilesystem fs;
            storage::WorldDirectory directory(fs, c.world, c.version, std::string(c.bundle().rules->id), c.entity_namespace);
            const auto saved = directory.recover().value().value().checkpoint;
            require(saved.extras.at("circuit:server").front() == std::byte{4}, "upgrade the server metadata");
            require(saved_column(saved.state, {}).saved_at == 100 && saved_column(saved.state, {1, 0}).saved_at == 100,
                    "each imported column stops at the Anvil clock");
            check_delays(saved.state, 100);
        }
        World resumed(c, data, World::Open::play);
        resumed.advance();
        resumed.commands().admit(ticket(1030, {}, 1)).value();
        resumed.advance();
        const auto loaded = resumed.engine().dump();
        require(loaded.time == 102 && saved_column(loaded, {}).generation == 1, "first column load occurs on tick 102");
        check_delays(loaded, 102);
        while (resumed.engine().time() < 106) resumed.advance();
        const BlockPos below{2, 0, 2};
        require(resumed.engine().block(level, below) == blocks::air(), "the fluid tick is still pending");
        resumed.advance();
        require(resumed.engine().block(level, below).value().is(BlockType::water), "the fluid starts flowing at tick 107");
    }
}

CIRCUIT_TEST("server legacy Anvil preserves a real zero clock after the world has advanced") {
    Temp temp;
    app::Config c;
    c.world = temp.path / "world";
    const auto data = server::load_server_data(c.bundle(), {}).value();
    write_snapshot(c, anvil_checkpoint(c, 0));
    {
        World started(c, data, World::Open::play);
        for (int i = 0; i < 10; ++i) started.advance();
        started.save(1000);
    }
    World reader(c, data, World::Open::existing);
    const auto state = reader.engine().dump();
    require(state.time == 10 && saved_column(state, {}).saved_at == 0, "the column still waits from tick zero");
    const auto output = temp.path / "export";
    reader.export_to(output);
    check_delays(server::anvil::import_world(output, c.bundle()).value().state, 10);
}

CIRCUIT_TEST("server legacy Anvil leaves old server checkpoints and logged inputs alone") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto unchanged = [&](storage::Checkpoint snapshot, bool logged = false) {
            Temp temp;
            c.world = temp.path;
            write_snapshot(c, std::move(snapshot), logged);
            World reader(c, data, World::Open::existing);
            const auto state = reader.engine().dump();
            require(state.time == (logged ? 101u : 100u) && saved_column(state, {}).saved_at == 0,
                    "do not reinterpret a saved zero clock without a complete import signature");
            check_delays(state, 100);
        };
        if (c.bundle().data_version == 4189) unchanged(anvil_checkpoint(c));
        // Even with spawnChunkRadius=0, startup admits LevelsStarted before saving.
        unchanged(anvil_checkpoint(c, 100, 3, 2));
        unchanged(anvil_checkpoint(c, 100, 3, 1, 1001));
        unchanged(anvil_checkpoint(c, 100, 2));
        unchanged(anvil_checkpoint(c, 100, 4));
        unchanged(anvil_checkpoint(c), true);
        auto mixed = anvil_checkpoint(c);
        mixed.state.level(level).chunks.back().generation = 1;
        unchanged(mixed);
        mixed.state.level(level).chunks.back().generation = 0;
        mixed.state.level(level).chunks.back().saved_at = 42;
        unchanged(mixed);
        mixed.state.level(level).chunks.back() = {{1, 0}, 0, ChunkLevel::entity_ticking, 31, 31};
        unchanged(mixed);
    }
}

SetGameRule spawn_radius(std::int32_t value) { return {"spawnChunkRadius", value}; }

void check_start(const WorldDump& state, int radius, ChunkPos center = {}) {
    const auto& tickets = state.tickets;
    const auto starts = std::ranges::count(tickets, TicketType::start, &Ticket::type);
    require(starts == (radius > 0 ? 1 : 0), "exactly one start ticket at a positive radius");
    if (radius == 0) return;
    const auto start = std::ranges::find(tickets, TicketType::start, &Ticket::type);
    require(start->id == 1 && start->center == center && start->dimension == level &&
            start->radius == 0 && start->level == 32 - radius && start->expires == 0, "start ticket at the saved spawn");
}

CIRCUIT_TEST("server rejects zero intervals before creating the world or appending to its log") {
    for (bool save : {true, false}) {
        Temp tmp;
        auto c = app::parse_config("floor-y=0\n");
        c.world = tmp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        (save ? c.autosave : c.sync) = 0;
        bool refused = false;
        try {
            World w(c, data, World::Open::play);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        require(refused && std::filesystem::is_empty(c.world), "invalid interval cannot create a partial world");
    }
}

// A case that runs ticks without a pause can reach the next early write or the
// next save before the helper threads had a processor for the last one. The
// server then skips it and says so. A case about that write waits here first.
void settled(World& world) {
    auto done = std::async(std::launch::async, [&] { world.finish_check(); });
    if (done.wait_for(std::chrono::minutes(5)) != std::future_status::ready) {
        std::cerr << "FAIL: the world writer did not finish in five minutes\n";
        std::_Exit(1); // its thread cannot be stopped from here
    }
    done.get();
}

CIRCUIT_TEST("early column files leave the current checkpoint and synced log authoritative") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        auto c = app::parse_config("floor-y=0\nautosave-ticks=20\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=1\n");
        c.world = tmp.path;
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump expected;
        storage::PosixFilesystem fs;
        const auto manifest = c.world / "manifest";
        std::vector<std::byte> initial;
        {
            World w(c, data, World::Open::play);
            settled(w);
            initial = fs.read_file(manifest).value();
            for (int t = 1; t <= 10; ++t) {
                w.advance();
                w.save_if_due(1100, true);
            }
            expected = w.engine().dump();
            // End this process's ownership without a shutdown checkpoint.
        }
        const auto files = fs.list(c.world).value();
        require(std::ranges::any_of(files, [](const auto& name) { return name.starts_with("col-"); }),
                "the preparatory write completed before unlocking");
        require(fs.read_file(manifest).value() == initial, "preparation cannot rotate the WAL");
        {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id));
            const auto record = dir.recover().value().value();
            require(!record.checkpoint.state.time && record.inputs.size() == 10 && record.notes.empty(),
                    "the entire prefix still belongs to the original segment");
        }
        World restored(c, data, World::Open::existing);
        require(restored.engine().dump() == expected && restored.next_ticket() == 1000, "no premature ticket metadata");
    }
}

CIRCUIT_TEST("scheduled saves use current columns and counters across manual saves and fallback") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int rules : {12, 13, 14}) {
            Temp tmp;
            auto c = app::parse_config("floor-y=0\nseed=41\nautosave-ticks=21\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=1\n");
            c.world = tmp.path;
            c.version = game;
            if (rules >= 13) c.set("entity-namespace", ns);
            if (rules == 14) c.set("player-rules", "true");
            const auto data = server::load_server_data(c.bundle(), {}).value();
            constexpr BlockPos first{1, 1, 3}, second{2, 1, 5};
            WorldDump expected;
            storage::PosixFilesystem fs;
            {
                World w(c, data, World::Open::play);
                const auto manifest = c.world / "manifest";
                const auto initial = fs.read_file(manifest).value();
                for (int t = 1; t <= 42; ++t) {
                    if (t == 16) w.commands().admit(place(first, blocks::redstone_block())).value();
                    if (t == 29) w.commands().admit(place(second, blocks::redstone_block())).value();
                    w.advance();
                    w.save_if_due(1100 + t, true);
                    w.finish_check(); // each save may become the fallback
                    if (t == 20) require(fs.read_file(manifest).value() == initial, "not before the first deadline");
                    if (t == 21) require(fs.read_file(manifest).value() != initial, "exact first cut");
                    if (t == 32) {
                        w.save(1132);
                        w.finish_check();
                    }
                    if (t == 33) w.commands().admit(place(first, blocks::air())).value();
                }
                expected = w.engine().dump();
            }
            {
                World restored(c, data, World::Open::existing);
                require(restored.next_ticket() == 1142 && restored.engine().dump() == expected, "actual cut counter and state");
                require(restored.engine().block(level, first) == blocks::air() &&
                        restored.engine().block(level, second) == blocks::redstone_block(), "post-preparation edits");
            }
            damage_latest_generation(c.world);
            World fallback(c, data, World::Open::existing);
            require(fallback.next_ticket() == 1132 && fallback.engine().dump() == expected,
                    "manual cut plus the last ten ticks reconstruct the same world");
        }
    }
}

CIRCUIT_TEST("server spawnChunkRadius changes the ticket that tick and matches the observed settled rings") {
    // c22-e2_spawn_radius on both official releases. The ticket changes in
    // the command tick. On 1.21.4 the radius-three rings finished loading
    // one tick later. These counts compare the settled states only.
    struct Sample {
        Tick tick;
        int radius, entities, blocks, border;
    };
    constexpr Sample observations[]{{1, 0, 0, 0, 0}, {40, 3, 25, 24, 32}, {80, 1, 1, 8, 16}, {120, 2, 9, 16, 24}};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        World w(c, data, World::Open::play);
        for (const auto& sample : observations) {
            while (w.engine().time() + 1 < sample.tick) w.advance();
            w.commands().admit(spawn_radius(sample.radius)).value();
            w.advance();
            check_start(w.engine().dump(), sample.radius);
            if (sample.tick == 40 && c.bundle().data_version == 4189) w.advance();
            const auto state = w.engine().dump();
            const auto& chunks = state.overworld().chunks;
            for (const auto& chunk : chunks) {
                const auto distance = chebyshev_distance(chunk.pos, {});
                const auto expected = sample.radius == 0 || distance > sample.radius + 1 ? ChunkLevel::unloaded
                                    : distance == sample.radius + 1 ? ChunkLevel::border
                                    : distance == sample.radius ? ChunkLevel::block_ticking
                                    : ChunkLevel::entity_ticking;
                require(chunk.level == expected, "settled level at each observed distance from spawn");
            }
            require(std::ranges::count(chunks, ChunkLevel::entity_ticking, &WorldDump::Chunk::level) == sample.entities &&
                    std::ranges::count(chunks, ChunkLevel::block_ticking, &WorldDump::Chunk::level) == sample.blocks &&
                    std::ranges::count(chunks, ChunkLevel::border, &WorldDump::Chunk::level) == sample.border,
                    std::format("{} radius {} settled ring counts", game, sample.radius));
        }
    }
}

CIRCUIT_TEST("server spawnChunkRadius ignores rejected, cancelled and unchanged requests and keeps other tickets") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        World w(c, data, World::Open::play);
        auto& queue = w.commands();
        queue.admit(ticket(1040, {50, 3}, 0)).value();
        w.advance();
        const auto initial = w.engine().dump();
        check_start(initial, 2);
        queue.admit(spawn_radius(-1)).value();
        queue.admit(spawn_radius(33)).value();
        queue.admit(SetGameRule{"spawnRadius", 0}).value();
        queue.admit(spawn_radius(0)).value();
        queue.admit(spawn_radius(2)).value();
        require(queue.cancel(queue.admit(spawn_radius(0)).value()), "cancel pending change");
        const auto next = queue.next_admission();
        w.advance();
        require(queue.next_admission() == next && w.engine().dump().tickets == initial.tickets, "no extra ticket commands");
        queue.admit(spawn_radius(1)).value();
        queue.admit(spawn_radius(3)).value();
        queue.admit(spawn_radius(33)).value();
        w.advance();
        check_start(w.engine().dump(), 3);
        queue.admit(spawn_radius(0)).value();
        w.advance();
        const auto disabled = w.engine().dump();
        check_start(disabled, 0);
        require(disabled.tickets.size() == 1 && disabled.tickets.front() == initial.tickets.back() &&
                disabled.tickets.front().id == 1040, "retain the forced ticket");
    }
}

CIRCUIT_TEST("server spawnChunkRadius journals effective changes once and replays them before startup") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("game-rule.spawnChunkRadius=0\nlog-sync-ticks=1\n");
        c.version = game;
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump expected;
        std::uint64_t first{};
        {
            World w(c, data, World::Open::play);
            w.advance();
            w.save(1000);
            first = w.commands().next_admission();
            w.commands().admit(spawn_radius(1)).value();
            w.advance();
            w.commands().admit(spawn_radius(0)).value();
            w.commands().admit(spawn_radius(3)).value();
            w.advance();
            expected = w.engine().dump();
        }
        {
            storage::PosixFilesystem fs;
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id));
            const auto recovered = dir.recover().value().value();
            const std::vector<TickInput> inputs{
                {2, {{first, spawn_radius(1)}, {first + 1, AddTicket{1, {}, 0, TicketType::start, 31}}}},
                {3, {{first + 2, spawn_radius(0)}, {first + 3, spawn_radius(3)}, {first + 4, RemoveTicket{1}},
                     {first + 5, AddTicket{1, {}, 0, TicketType::start, 29}}}},
            };
            require(recovered.inputs == inputs, "original admissions followed by the final ticket update in each tick");
        }
        {
            World reader(c, data, World::Open::existing);
            require(reader.engine().dump() == expected && reader.commands().next_admission() == first + 6,
                    "read-only recovery consumes every logged command once");
        }
        World reopened(c, data, World::Open::play);
        reopened.advance();
        check_start(reopened.engine().dump(), 3);
        reopened.commands().admit(spawn_radius(0)).value();
        reopened.advance();
        check_start(reopened.engine().dump(), 0);
    }
}

CIRCUIT_TEST("server spawnChunkRadius leaves old rule-only journals intact and uses the saved spawn on play") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        {
            storage::PosixFilesystem fs;
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id));
            dir.checkpoint_columns(anvil_checkpoint(c, 100, 3, 2, 1000, BlockPos{-17, 10, 81})).value();
            dir.append({101, {{2, spawn_radius(3)}}}, true).value();
        }
        {
            World old(c, data, World::Open::existing);
            const auto state = old.engine().dump();
            require(state.game_rules.at("spawnChunkRadius") == 3 && state.tickets.empty(),
                    "old logs have no derived command to replay");
        }
        World upgraded(c, data, World::Open::play);
        upgraded.advance();
        check_start(upgraded.engine().dump(), 3, {-2, 5});
        upgraded.commands().admit(spawn_radius(1), DimensionId::the_nether).value();
        upgraded.advance();
        check_start(upgraded.engine().dump(), 1, {-2, 5});
    }
}

CIRCUIT_TEST("server world bounds reject an unreachable start ring before changing a live ticket or its log") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const BlockPos spawn : {BlockPos{world_border - 64, 10, 0}, BlockPos{0, 10, -world_border + 63}}) {
            Temp temp;
            app::Config c;
            c.version = game;
            c.world = temp.path;
            const auto data = server::load_server_data(c.bundle(), {}).value();
            write_snapshot(c, anvil_checkpoint(c, 100, 3, 2, 1000, spawn));
            WorldDump expected;
            bool refused = false;
            {
                World w(c, data, World::Open::play);
                w.advance();
                check_start(w.engine().dump(), 0);
                w.commands().admit(spawn_radius(2)).value();
                w.advance();
                expected = w.engine().dump();
                check_start(expected, 2, chunk_of(spawn));
                w.commands().admit(spawn_radius(3)).value();
                try { w.advance(); } catch (const std::invalid_argument&) { refused = true; }
                require(w.engine().dump() == expected, "failed enlargement preserves the old rule, ticket and tick");
            }
            World reader(c, data, World::Open::existing);
            require(refused && reader.engine().dump() == expected, "reject before logging any part of the tick");
        }
    }
}

CIRCUIT_TEST("server world bounds keep an unplayable save readable and refuse an upgrade before publication") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const BlockPos spawn{world_border, 10, 0};
        auto snapshot = anvil_checkpoint(c, 100, 3, 2, 1000, spawn);
        snapshot.state.game_rules.at("spawnChunkRadius") = 15;
        write_snapshot(c, std::move(snapshot));
        storage::PosixFilesystem fs;
        const auto manifest = fs.read_file(c.world / "manifest").value();
        bool refused = false;
        try { World w(c, data, World::Open::play); } catch (const std::invalid_argument&) { refused = true; }
        require(refused && fs.read_file(c.world / "manifest").value() == manifest,
                "no metadata upgrade with an out-of-bounds start ring");
        const auto output = temp.path / "export";
        World reader(c, data, World::Open::existing);
        reader.export_to(output);
        const auto imported = server::anvil::import_world(output, c.bundle()).value();
        require(imported.report.spawn == spawn && imported.state.game_rules.at("spawnChunkRadius") == 15,
                "read-only recovery still exports the original spawn and radius");
    }
}

CIRCUIT_TEST("server world bounds validate an Anvil spawn before creating the destination") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto source = temp.path / "source";
        auto state = anvil_checkpoint(c).state;
        state.game_rules.clear(); // The default radius of two also needs a border ring.
        server::anvil::ExportOptions options;
        options.spawn = {0, 10, -world_border + 47};
        server::anvil::export_world(state, c.bundle(), source, options).value();
        bool refused = false;
        try { app::import_from(c, data, source, false); } catch (const std::invalid_argument&) { refused = true; }
        require(refused && !std::filesystem::exists(c.world), "refuse the invalid import before creating a world");
    }
}

CIRCUIT_TEST("server world bounds reserve a recoverable admission after the final derived ticket command") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (bool fits : {true, false}) {
            Temp temp;
            app::Config c;
            c.version = game;
            c.world = temp.path;
            const auto data = server::load_server_data(c.bundle(), {}).value();
            // Startup needs two admissions. Changing the radius needs the
            // rule itself, a removal and an addition, in that order.
            auto snapshot = anvil_checkpoint(c, 100, 3, INT64_MAX - (fits ? 5 : 4));
            snapshot.state.game_rules.clear();
            write_snapshot(c, std::move(snapshot));
            WorldDump expected;
            bool refused = false;
            {
                World w(c, data, World::Open::play);
                w.advance();
                expected = w.engine().dump();
                check_start(expected, 2);
                w.commands().admit(spawn_radius(3)).value();
                try { w.advance(); } catch (const std::overflow_error&) { refused = true; }
                if (fits) {
                    expected = w.engine().dump();
                    check_start(expected, 3);
                }
            }
            const std::uint64_t next = fits ? INT64_MAX : INT64_MAX - 2;
            {
                World reader(c, data, World::Open::existing);
                require(refused == !fits && reader.engine().dump() == expected, "only complete replayable batches reach disk");
                require(reader.commands().next_admission() == next, "the next admission still fits signed server metadata");
            }
            // Restart needs a removal, LevelsStarted and a new start ticket.
            // Neither counter has space for all three.
            storage::PosixFilesystem fs;
            const auto manifest = fs.read_file(c.world / "manifest").value();
            bool exhausted = false;
            try { World w(c, data, World::Open::play); } catch (const std::overflow_error&) { exhausted = true; }
            require(exhausted && fs.read_file(c.world / "manifest").value() == manifest,
                    "refused startup leaves the old generations and journal available");
            World reader(c, data, World::Open::existing);
            require(reader.engine().dump() == expected && reader.commands().next_admission() == next,
                    "a failed startup cannot invalidate the last usable admission");
        }
    }
}

CIRCUIT_TEST("layered worlds retain the generator through a journal and reject configuration drift") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = version;
        c.world = temp.path;
        c.rules["spawnChunkRadius"] = 0;
        c.flat_type = true;
        c.flat_layers = {{"minecraft:bedrock", 1}, {"minecraft:air", 17}, {"minecraft:stone", 1}};
        const auto& bundle = c.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        const auto top = bundle.world.min_y + 18;
        {
            World w(c, data, World::Open::play);
            require(w.spawn().y == top + 1., "new spawn stands on the last layer");
            w.advance();
            w.save(1010);
            w.commands().admit(ticket(1040, {-1, 0}, 0)).value();
            w.advance();
        }
        storage::PosixFilesystem fs;
        {
            storage::WorldDirectory directory(fs, c.world, c.version, std::string(bundle.rules->id));
            const auto recovered = directory.recover().value().value();
            const auto& metadata = recovered.checkpoint.extras.at("circuit:server");
            require(metadata.front() == std::byte{5} && recovered.inputs.size() == 1, "v5 plus one journal tick");
        }
        const auto before = fs.read_file(c.world / "manifest").value();
        auto bare = c;
        bare.flat_type = false;
        bare.flat_layers.clear();
        {
            World w(bare, data, World::Open::existing);
            require(w.spawn().y == top + 1. && w.engine().time() == 2, "recover before another writable open");
        }
        auto changed = c;
        changed.flat_layers.front().block = "minecraft:obsidian";
        auto legacy = bare;
        legacy.explicit_floor = true;
        legacy.floor_y = top;
        for (const auto* other : {&changed, &legacy}) {
            bool refused = false;
            try { World invalid(*other, data, World::Open::play); } catch (const std::invalid_argument&) { refused = true; }
            require(refused && fs.read_file(c.world / "manifest").value() == before, "reject edits before publishing");
        }
        { World w(bare, data, World::Open::play); w.advance(); w.save(1050); }
        World w(c, data, World::Open::existing);
        require(w.spawn().y == top + 1. && w.engine().time() == 3, "save the recovered layers even without config");
    }
}

CIRCUIT_TEST("layer metadata is bounded and cannot silently replace a legacy floor") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = version;
        c.rules["spawnChunkRadius"] = 0;
        const auto& b = c.bundle();
        const auto data = server::load_server_data(b, {}).value();
        for (int failure = 0; failure != 6; ++failure) {
            Temp temp;
            c.world = temp.path;
            { World w(c, data, World::Open::play); }
            storage::PosixFilesystem fs;
            if (failure > 0) {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(b.rules->id));
                auto saved = dir.recover().value().value().checkpoint;
                auto& bytes = saved.extras.at("circuit:server");
                require(bytes.front() == std::byte{4}, "legacy config retains its previous encoding");
                bytes[0] = std::byte{5};
                protocol::Writer extra;
                if (failure == 1) extra.varint(0);
                if (failure == 2) extra.varint(b.world.height + 1);
                if (failure == 3) extra.varint(1).string("minecraft:stone", 64);
                if (failure == 4) extra.varint(1).string("minecraft:stone", 64).varint(1);
                if (failure == 5) extra.varint(1).string("minecraft:unknown", 64).varint(4);
                const auto suffix = extra.take();
                bytes.insert(bytes.end(), suffix.begin(), suffix.end());
                dir.checkpoint_columns(std::move(saved)).value();
            }
            auto settings = c;
            if (!failure) {
                settings.flat_type = true;
                settings.flat_layers = {{"minecraft:bedrock", 1}};
            }
            const auto before = fs.read_file(c.world / "manifest").value();
            bool refused = false;
            try { World invalid(settings, data, World::Open::play); }
            catch (const std::invalid_argument&) { refused = true; }
            catch (const std::runtime_error&) { refused = true; }
            require(refused && fs.read_file(c.world / "manifest").value() == before, "no generator substitution");
        }
    }
}

CIRCUIT_TEST("the saved force-load selection is independent in each dimension and never replaces the live journal") {
    // Without local commands, operators from the access lists do the same.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool clean : {false, true}) for (bool local : {false, true}) {
        Temp temp;
        auto c = app::parse_config("online-mode=false\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1\n");
        c.allow_local_commands = local;
        c.version = game;
        c.set("entity-namespace", ns);
        c.set("player-rules", "v15");
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto nether = DimensionId::the_nether;
        WorldDump running;
        Ticket original;
        {
            World w(c, data, World::Open::play);
            std::uint32_t next = 1000;
            for (auto d : level_order) w.commands().admit(ticket(next++, {}, 0), d).value();
            w.advance();
            w.save(next);
            const auto first = w.engine().dump();
            require(first.tickets.size() == 3 && first.tickets.at(1).dimension == nether, "one mark per dimension");
            original = first.tickets.at(1);

            // The last add changed only the Nether list. The other two
            // worlds ended with a duplicate, which affects 1.21.4 only.
            for (auto d : level_order) w.commands().admit(ticket(next++, {1, 0}, 0), d).value();
            w.commands().admit(ticket(next++, {2, 0}, 0), nether).value();
            w.advance();
            w.save(next, World::SavePoint::checkpoint, {false, true, false});
            for (const auto& mark : first.tickets) w.commands().admit(RemoveTicket{mark.id}, mark.dimension).value();
            w.advance();
            running = w.engine().dump();
            require(running.tickets.size() == 4 && next == 1007, "all live removals committed");
            // The last removal changed both outer lists but was repeated
            // in the Nether. The selected Nether list must include column 2.
            if (clean) w.save(next, World::SavePoint::shutdown, {true, false, true});
            require(w.engine().dump() == running, "the simulation does not inherit a shutdown projection");
        }
        auto expected = running;
        const bool rollback = clean && c.bundle().data_version == 4189;
        if (rollback) expected.tickets.insert(expected.tickets.begin(), original);
        {
            World read(c, data, World::Open::existing);
            require(read.engine().dump() == expected && read.next_ticket() == 1007,
                    "only a clean stop can restore the previously saved Nether list");
        }
        if (rollback) damage_latest_generation(c.world);
        World restored(c, data, World::Open::play);
        require(restored.session_state().tickets == expected.tickets && restored.next_ticket() == 1007,
                "the fallback and the next startup expose the selected marks");
    }
}

CIRCUIT_TEST("forceload clean stop keeps the previous marks without rewinding the journal or ticket IDs") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("allow-local-commands=true\nonline-mode=false\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1\n");
        c.version = game;
        c.world = temp.path;
        const bool classic = c.bundle().data_version == 4189;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump running;
        std::vector<Ticket> prior;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(ticket(1000, {}, 0)).value();
            w.commands().admit(ticket(1001, {}, 0)).value();
            w.advance();
            w.save(1002);
            prior = w.engine().dump().tickets;
            require(prior.size() == 2, "multiple marks on one column");
            w.commands().admit(RemoveTicket{1000}).value();
            w.commands().admit(RemoveTicket{1001}).value();
            w.commands().admit(ticket(1002, {2, 0}, 0)).value();
            w.commands().admit(ticket(1003, {}, 0), DimensionId::the_nether).value();
            w.commands().admit(AddTicket{1004, {}, 0, TicketType::portal, 30, 300}).value();
            w.advance();
            w.save(1005, World::SavePoint::checkpoint, false);
            w.commands().admit(ticket(1005, {3, 0}, 0)).value();
            w.advance();
            running = w.engine().dump();
            w.save(1006, World::SavePoint::shutdown, false);
            require(w.engine().dump() == running, "shutdown does not alter the engine");
            bool refused = false;
            try { w.advance(); } catch (const std::logic_error&) { refused = true; }
            require(refused && w.engine().dump() == running, "no new journal segment after the clean stop");
            refused = false;
            try { w.save(1006); } catch (const std::logic_error&) { refused = true; }
            require(refused, "a later checkpoint cannot overwrite the shutdown decision");
        }
        auto expected = running;
        if (classic) {
            prior.push_back(running.tickets.at(1));
            prior.push_back(running.tickets.at(2));
            expected.tickets = prior;
        }
        {
            World saved(c, data, World::Open::existing);
            require(saved.engine().dump() == expected && saved.next_ticket() == 1006,
                    "only managed overworld marks can differ from the running state");
        }
        if (classic) {
            damage_latest_generation(c.world);
        }
        World resumed(c, data, World::Open::play);
        require(resumed.session_state().tickets == expected.tickets && resumed.next_ticket() == 1006,
                "recovered session uses the clean-stop list, including after fallback");
        resumed.advance();
        require(resumed.engine().dump().tickets == expected.tickets, "restored tickets survive startup");
    }
}

CIRCUIT_TEST("forceload recovery keeps live marks from a checkpoint and later journal after an unclean stop") {
    Temp temp;
    auto c = app::parse_config("game-version=java-1.21.4\nonline-mode=false\nallow-local-commands=true\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1\n");
    c.world = temp.path;
    const auto data = server::load_server_data(c.bundle(), {}).value();
    WorldDump expected;
    {
        World w(c, data, World::Open::play);
        w.commands().admit(ticket(1000, {}, 0)).value();
        w.advance();
        w.save(1001, World::SavePoint::checkpoint, false);
        w.commands().admit(ticket(1001, {1, 0}, 0)).value();
        w.advance();
        expected = w.engine().dump();
    }
    World w(c, data, World::Open::play);
    require(w.engine().dump() == expected && w.next_ticket() == 1002, "crash recovery uses all durable commands");
}

void export_marked_columns(const app::Config& c, const std::filesystem::path& target,
                           const server::anvil::ExportOptions& options) {
    auto state = anvil_checkpoint(c).state;
    // A current-format snapshot records the freeze time on each column.
    for (auto& column : state.level(level).chunks) column.saved_at = state.time;
    server::anvil::export_world(state, c.bundle(), target, options).value();
}

CIRCUIT_TEST("a fixed biome survives recovery, journal-only terrain, a second save and Anvil conversion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        c.rules["spawnChunkRadius"] = 0;
        c.sync = 1;
        c.flat_type = true;
        c.flat_layers = {{"minecraft:stone", 4}};
        c.flat_biome = "minecraft:desert";
        const auto& bundle = c.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            require(w.flat_biome() == c.flat_biome, "new world");
            w.commands().admit(ticket(1000, {}, 0)).value();
            w.advance();
            w.save(1001);
            w.commands().admit(ticket(1001, {3, 0}, 0)).value();
            w.advance();
            expected = w.engine().dump();
        }
        storage::PosixFilesystem fs;
        {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id));
            const auto recovered = dir.recover().value().value();
            const auto& bytes = recovered.checkpoint.extras.at("circuit:server");
            require(bytes.front() == std::byte{6} && recovered.inputs.size() == 1, "biome and one logged advance");
        }
        const auto before = fs.read_file(c.world / "manifest").value();
        auto changed = c;
        for (const auto* name : {"minecraft:plains", "minecraft:forest"}) {
            changed.flat_biome = name;
            bool rejected = false;
            try { World invalid(changed, data, World::Open::play); } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected && fs.read_file(c.world / "manifest").value() == before, "biome is part of the generator");
        }
        app::Config bare;
        bare.version = game;
        bare.world = c.world;
        {
            World recovered(bare, data, World::Open::play);
            require(recovered.flat_biome() == c.flat_biome && recovered.engine().dump() == expected, "restore before replay");
            recovered.save(1002);
        }
        const auto target = temp.path / "export";
        {
            // Both directories as a shell completes them, with a separator.
            auto completed = c;
            completed.world /= "";
            World existing(completed, data, World::Open::existing);
            require(existing.flat_biome() == c.flat_biome, "second checkpoint");
            existing.export_to(target / "");
        }
        changed.world = temp.path / "refused";
        bool refused = false;
        try { app::import_from(changed, data, target, false); } catch (const std::invalid_argument&) { refused = true; }
        require(refused && !std::filesystem::exists(changed.world), "check the imported biome before publication");
        bare.world = temp.path / "import";
        const auto report = app::import_from(bare, data, target, false);
        require(report.flat_layers == c.flat_layers && report.flat_biome == c.flat_biome, "read the exported generator");
        require(report.level_name == c.world.filename().string(), "the level has the name of its directory");
        World reader(bare, data, World::Open::existing);
        require(reader.flat_biome() == c.flat_biome, "imported without explicit configuration");
    }
}

CIRCUIT_TEST("an imported stone floor in a different biome retains its explicit layers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        server::anvil::ExportOptions settings;
        settings.flat_layers = {{"minecraft:air", 3}, {"minecraft:stone", 1}};
        settings.flat_biome = "minecraft:desert";
        const auto source = temp.path / "original";
        export_marked_columns(c, source, settings);
        auto floor = c;
        floor.explicit_floor = true;
        bool refused = false;
        try { app::import_from(floor, data, source, false); } catch (const std::invalid_argument&) { refused = true; }
        require(refused && !std::filesystem::exists(c.world), "a legacy floor would lose the biome");
        app::import_from(c, data, source, false);
        World w(c, data, World::Open::existing);
        const auto copy = temp.path / "copy";
        w.export_to(copy);
        const auto round_trip = server::anvil::import_world(copy, c.bundle(), {.read_flat_biome = true}).value();
        require(round_trip.report.flat_biome == settings.flat_biome && round_trip.report.flat_layers == settings.flat_layers,
                "keep the selected generator through a second Anvil conversion");
    }
}

CIRCUIT_TEST("saved biome validation rejects missing, noncanonical, unknown and trailing fields before publication") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        c.rules["spawnChunkRadius"] = 0;
        const auto& b = c.bundle();
        const auto data = server::load_server_data(b, {}).value();
        for (auto name : {"", "desert", "minecraft:absent", "minecraft:plains", "minecraft:desert"}) {
            Temp temp;
            c.world = temp.path;
            { World initial(c, data, World::Open::play); }
            storage::PosixFilesystem fs;
            {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(b.rules->id));
                auto saved = dir.recover().value().value().checkpoint;
                auto& bytes = saved.extras.at("circuit:server");
                bytes[0] = std::byte{6};
                protocol::Writer suffix;
                suffix.varint(1).string("minecraft:stone", 64).varint(4);
                if (*name) suffix.string(name, 64);
                if (std::string_view{name} == "minecraft:desert") suffix.u8(0);
                auto tail = suffix.take();
                bytes.insert(bytes.end(), tail.begin(), tail.end());
                dir.checkpoint_columns(std::move(saved)).value();
            }
            const auto before = fs.read_file(c.world / "manifest").value();
            bool refused = false;
            try { World invalid(c, data, World::Open::play); } catch (const std::runtime_error&) { refused = true; }
            require(refused && fs.read_file(c.world / "manifest").value() == before, "invalid biome metadata");
        }
    }
}

template <typename F>
bool refuses_start(F&& action) {
    try { action(); }
    catch (const std::runtime_error&) { return true; }
    catch (const std::invalid_argument&) { return true; }
    return false;
}

CIRCUIT_TEST("adventure configuration and the active mode survive journal replay and column fallback") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("game-mode=adventure\nfloor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = id;
        c.world = temp.path / "world";
        c.set("entity-namespace", ns);
        require(refuses_start([&] { (void)c.bundle(); }), "legacy world");
        c.set("player-rules", "true");
        require(refuses_start([&] { (void)c.bundle(); }), "v14 world");
        c.set("player-rules", "v15");
        const auto& bundle = c.bundle();
        require(c.game_mode == 2 && bundle.rules->id == portal_rules, "later option selects the rules");
        const auto data = server::load_server_data(bundle, {}).value();
        constexpr PlayerKey alex{4, 2};
        WorldDump expected;
        {
            World world(c, data, World::Open::play);
            world.commands().admit(PlayerPresence{alex, {.5, 1., .5}}).value();
            world.commands().admit(PlayerMode{alex, 0}).value();
            world.advance();
            world.save(1100);
            world.commands().admit(PlayerMode{alex, 2, true}).value();
            world.advance();
            expected = world.engine().dump();
            require(world.engine().player(alex)->avatar->game_mode == 2, "live switch");
        }
        {
            World replay(c, data, World::Open::existing);
            require(replay.engine().dump() == expected, "tag 82 recovered on the old snapshot");
        }
        {
            World resumed(c, data, World::Open::play);
            require(resumed.engine().player(alex)->avatar->game_mode == 2, "disconnect retains mode");
            resumed.save(1101);
            expected = resumed.engine().dump();
        }
        {
            World cold(c, data, World::Open::existing);
            require(cold.engine().dump() == expected, "marked generation");
        }
        damage_latest_generation(c.world);
        World fallback(c, data, World::Open::existing);
        require(fallback.engine().dump() == expected, "older generation plus journal");
    }
}

CIRCUIT_TEST("empty void terrain survives startup, replay, Anvil and later column generation without a floor") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) for (bool list : {false, true}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        c.sync = 1;
        c.rules["spawnChunkRadius"] = 0;
        c.flat_type = true;
        c.void_preset = gameplay::VoidPreset{list};
        c.flat_biome = "minecraft:the_void";
        const auto& bundle = c.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        constexpr auto level = DimensionId::overworld;
        const Vec3 spawn{8.5, -64, 8.5};
        const auto terrain = [&](World& w, int x) {
            require(w.void_preset() && w.flat_biome() == c.flat_biome && w.spawn() == spawn, "preserve minimum-height spawn and biome");
            for (int y = -64; y < 320; ++y)
                require(w.engine().block(level, {x, y, 0}) == blocks::air(), "empty generated column");
        };
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(ticket(1000, {}, 0)).value();
            w.advance();
            terrain(w, 0);
            w.save(1001);
            w.commands().admit(ticket(1001, {3, 0}, 0)).value();
            w.advance();
            terrain(w, 48);
            expected = w.engine().dump();
        }
        storage::PosixFilesystem fs;
        {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id));
            const auto recovered = dir.recover().value().value();
            const auto& bytes = recovered.checkpoint.extras.at("circuit:server");
            require(bytes.front() == std::byte{8} && bytes.back() == (list ? std::byte{1} : std::byte{}) && recovered.inputs.size() == 1,
                    "preserve generator and structure flag before the first journal-only access");
        }
        const auto manifest = fs.read_file(c.world / "manifest").value();
        app::Config bare;
        bare.version = game;
        bare.world = c.world;
        auto conflicting = c;
        conflicting.void_preset = gameplay::VoidPreset{!list};
        auto solid = c;
        solid.void_preset.reset();
        solid.flat_layers = {{"minecraft:stone", 1}};
        auto floor = bare;
        floor.explicit_floor = true;
        for (auto& bad : {conflicting, solid, floor})
            require(refuses_start([&] { World rejected(bad, data, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == manifest, "refuse a new generator before replay");
        {
            World w(bare, data, World::Open::play);
            require(w.engine().dump() == expected, "the first new column is reconstructed from the journal");
            terrain(w, 48);
            w.save(1002);
        }
        const auto target = temp.path / "export";
        {
            World w(bare, data, World::Open::existing);
            w.export_to(target);
        }
        for (auto bad : {conflicting, solid, floor}) {
            bad.world = temp.path / "refused";
            require(refuses_start([&] { app::import_from(bad, data, target, false); }) &&
                    !std::filesystem::exists(bad.world), "import conflict before publication");
        }
        bare.world = temp.path / "import";
        auto report = app::import_from(bare, data, target, false);
        require(report.void_preset == c.void_preset && report.flat_layers.empty() && report.flat_biome == c.flat_biome &&
                report.spawn == BlockPos{8, -65, 8}, "preserve the empty generator across conversion");
        World w(bare, data, World::Open::play);
        w.commands().admit(ticket(2000, {6, 0}, 0)).value();
        w.advance();
        terrain(w, 96);
    }
}

CIRCUIT_TEST("empty void metadata rejects a forged floor, spawn, biome, experiment or structure flag") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto base = anvil_checkpoint(c, 0);
        const auto bytes = [&](int floor, int y, std::string_view biome, int count = 0, std::string_view pack = {}) {
            protocol::Writer w;
            w.varint(8).i32(floor).i32(8).i32(y).i32(8).i64(1).i32(1000).string(data.fingerprint(), 64)
                .boolean(true).varint(count);
            if (count) w.string("minecraft:stone", 64).varint(1);
            w.string(biome, 64).string(pack, 64).boolean(true);
            return w.take();
        };
        const auto verify = [&](protocol::Bytes metadata, bool ok) {
            Temp temp;
            c.world = temp.path;
            auto snapshot = base;
            snapshot.extras["circuit:server"] = std::move(metadata);
            write_snapshot(c, std::move(snapshot));
            storage::PosixFilesystem fs;
            const auto before = fs.read_file(c.world / "manifest").value();
            const bool refused = refuses_start([&] { World w(c, data, World::Open::play); });
            require(refused != ok && (ok || fs.read_file(c.world / "manifest").value() == before),
                    "check the complete generator before publishing a checkpoint");
        };
        const auto name = "minecraft:the_void";
        const auto good = bytes(-65, -65, name);
        verify(good, true);
        verify(bytes(-64, -65, name), false);
        verify(bytes(-65, INT32_MAX, name), false);
        verify(bytes(-65, INT32_MIN, name), false);
        verify(bytes(-65, -66, name), false);
        verify(bytes(-65, -64, name), false);
        verify(bytes(-65, -65, "minecraft:plains"), false);
        verify(bytes(-65, -65, name, 1), false);
        verify(bytes(-65, -65, name, 0, "unknown"), false);
        auto damaged = good;
        damaged.back() = std::byte{2};
        verify(damaged, false);
        damaged.pop_back();
        verify(damaged, false);
        damaged = good;
        damaged.push_back(std::byte{});
        verify(damaged, false);
    }
}

CIRCUIT_TEST("built-in pack selection and deferred startup cannot publish an unverified world") {
    Temp temp;
    app::Config c;
    c.world = temp.path / "world";
    c.set("builtin-pack", "trade_rebalance");
    require(refuses_start([&] { c.set("builtin-pack", "trade_rebalance"); }) &&
            refuses_start([] { (void)app::parse_config("builtin-pack=\n"); }) &&
            refuses_start([] { (void)app::parse_config("builtin-pack=trade_rebalance\nbuiltin-pack=trade_rebalance\n"); }),
            "a built-in selection is explicit and names each pack once across settings");
    const auto regular = server::load_server_data(c.bundle(), {}).value();
    require(refuses_start([&] { World missing(c, World::Open::play); }) &&
            refuses_start([&] { World substituted(c, regular, World::Open::play); }) &&
            !std::filesystem::exists(c.world), "missing data leaves the target unused");
    c.builtin_pack.clear();
    {
        World prepared(c, World::Open::prepare);
        require(prepared.loaded_data() && prepared.loaded_data()->experiment().empty(), "ordinary initial data");
        for (int action = 0; action < 3; ++action) {
            bool refused = false;
            try {
                if (action == 0) prepared.advance();
                if (action == 1) prepared.save(1000);
                if (action == 2) prepared.save_if_due(1000, true);
            } catch (const std::logic_error&) { refused = true; }
            require(refused, "a listener must bind before publication");
        }
    }
    require(!std::filesystem::exists(c.world), "abandoning startup leaves a fresh destination clean");
    World late(c, World::Open::prepare);
    {
        World first(c, World::Open::play);
        first.advance();
        first.save(1000);
    }
    storage::PosixFilesystem fs;
    const auto initial = fs.read_file(c.world / "manifest").value();
    c.builtin_pack = "trade_rebalance";
    require(refuses_start([&] { late.start(); }) && refuses_start([&] { World upgrade(c, World::Open::play); }) &&
            fs.read_file(c.world / "manifest").value() == initial, "a new or different selection cannot replace an existing world");
}

void natural_experiments(bool recent) {
    {
        const auto* reports = official_reports(recent ? "CIRCUIT_BIOME_REPORTS_1_21_8" : "CIRCUIT_BIOME_REPORTS_1_21_4");
        const auto* jar = official_jar(recent ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!reports || !jar) return;
        for (const std::string name : {"minecart_improvements", "redstone_experiments", "trade_rebalance"}) {
            Temp temp;
            auto c = app::parse_config(std::string("entity-namespace=") + ns +
                "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\nomit-pristine-columns=true\n");
            c.version = recent ? "java-1.21.8" : "java-1.21.4";
            c.packs = {jar, {}, reports};
            c.world = temp.path / "live";
            c.builtin_pack = name;
            if (name == "minecart_improvements") c.set("game-rule.minecartMaxSpeed", "68");
            c.density_preset = "minecraft:normal";
            WorldDump expected;
            std::shared_ptr<const server::ServerData> data;
            {
                World w(c, World::Open::play);
                data = w.loaded_data();
                require(data && data->game && data->game->minecart_improvements == (name == "minecart_improvements") &&
                        data->game->redstone_experiments == (name == "redstone_experiments") &&
                        data->game->trade_rebalance == (name == "trade_rebalance"), "only the selected flag applies");
                w.commands().admit(ticket(1000, {3, 0}, 0)).value();
                w.advance();
                w.save(1001);
                expected = w.engine().dump();
            }
            auto saved = c;
            saved.rules.clear();
            if (name == "minecart_improvements") require(expected.game_rules.at("minecartMaxSpeed") == 68, "launch limit");
            saved.density_preset.clear();
            saved.builtin_pack = name == "trade_rebalance" ? "redstone_experiments" : "trade_rebalance";
            require(refuses_start([&] { World w(saved, World::Open::existing); }), "reject selection before replay");
            saved.builtin_pack.clear();
            saved.omit_pristine_columns = false;
            const auto target = temp.path / "anvil";
            {
                World w(saved, World::Open::existing);
                require(w.loaded_data()->experiment() == name && w.engine().dump() == expected,
                        "original feature selection is recovered without launch overrides");
                const auto out = w.export_to(target);
                require(out.experiment && out.experiment->fingerprint == data->fingerprint(), "natural export binding");
            }
            c.world = temp.path / "copy";
            const auto in = app::import_from(c, *data, target, false);
            require(in.experiment && in.experiment->name == name && in.experiment->fingerprint == data->fingerprint(),
                    "level features and noise preset must agree on reimport");
        }
    }
}
CIRCUIT_TEST("compact natural worlds of 1.21.4 bind one built-in experiment before regenerating the first column") {
    natural_experiments(false);
}
CIRCUIT_TEST("compact natural worlds of 1.21.8 bind one built-in experiment before regenerating the first column") {
    natural_experiments(true);
}

CIRCUIT_TEST("built-in packs persist the generator, stack and release across replay, fallback and Anvil conversion") {
    for (const bool recent : {false, true}) {
        const auto* jar = official_jar(recent ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        for (const bool empty : {false, true}) for (const std::string name : {"minecart_improvements", "redstone_experiments", "trade_rebalance"}) {
            Temp temp;
            auto c = app::parse_config("builtin-pack=" + name + "\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
            c.version = recent ? "java-1.21.8" : "java-1.21.4";
            c.packs.vanilla_jar = jar;
            c.world = temp.path / "world";
            if (empty) {
                c.flat_type = true;
                c.flat_biome = "minecraft:the_void";
                c.void_preset = gameplay::VoidPreset{name == "trade_rebalance"};
            } else if (name != "minecart_improvements") {
                c.flat_type = true;
                c.flat_layers = {{"minecraft:stone", 4}};
                if (name == "trade_rebalance") c.flat_biome = "minecraft:desert";
            }
            const auto& bundle = c.bundle();
            WorldDump expected;
            std::shared_ptr<const server::ServerData> prepared;
            {
                World w(c, World::Open::prepare);
                prepared = w.loaded_data();
                require(prepared && prepared->experiment() == name && prepared->experiment_protocol() == bundle.protocol &&
                        !prepared->registry_packets().empty(), "verified listener and simulation source");
                w.start();
                bool duplicate = false;
                try { w.start(); } catch (const std::logic_error&) { duplicate = true; }
                require(duplicate, "exactly one startup");
                w.commands().admit(ticket(1000, {}, 0)).value();
                w.advance();
                w.save(1001);
                w.commands().admit(ticket(1001, {3, 0}, 0)).value();
                w.advance();
                expected = w.engine().dump();
            }
            storage::PosixFilesystem fs;
            {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id));
                const auto recovered = dir.recover().value().value();
                require(recovered.checkpoint.extras.at("circuit:server").front() == (empty ? std::byte{8} : std::byte{7}) &&
                        recovered.inputs.size() == 1,
                        "experimental application header and one journalled tick");
            }
            app::Config reopen;
            reopen.version = c.version;
            reopen.world = c.world;
            const auto initial = fs.read_file(c.world / "manifest").value();
            auto wrong = c;
            wrong.builtin_pack = name == "trade_rebalance" ? "redstone_experiments" : "trade_rebalance";
            require(refuses_start([&] { World w(reopen, World::Open::play); }) &&
                    refuses_start([&] { World w(wrong, *prepared, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == initial, "no implicit downgrade or conflicting selection");
            reopen.packs.vanilla_jar = jar;
            const auto target = temp.path / "output";
            {
                World w(reopen, World::Open::existing);
                const auto data = w.loaded_data();
                require(data && data->experiment() == name && data->fingerprint() == prepared->fingerprint() &&
                        w.engine().dump() == expected && w.flat_biome() == c.flat_biome && w.void_preset() == empty,
                        "saved identity supplies the selection before recovery");
                const auto report = w.export_to(target);
                require(report.experiment && report.experiment->name == name &&
                        report.experiment->fingerprint == prepared->fingerprint(), "explicit experimental export");
            }
            require(fs.read_file(c.world / "manifest").value() == initial, "export preserves the manifest");
            damage_latest_generation(c.world);
            {
                World w(reopen, *prepared, World::Open::existing);
                require(w.engine().dump() == expected, "older generation and both journal segments share the same identity");
            }
            c.world = temp.path / "imported";
            auto plain = c;
            plain.builtin_pack.clear();
            require(refuses_start([&] { app::import_from(plain, *prepared, target, false); }) &&
                    !std::filesystem::exists(c.world), "prepared data alone cannot opt in an import");
            const auto report = app::import_from(c, *prepared, target, false);
            require(report.experiment && report.experiment->name == name && report.flat_biome == c.flat_biome &&
                    report.void_preset == c.void_preset &&
                    report.experiment->fingerprint == prepared->fingerprint(), "imported verified identity");
            reopen.world = c.world;
            wrong.world = c.world;
            const auto before = fs.read_file(c.world / "manifest").value();
            auto overlay = reopen;
            overlay.packs.packs.emplace_back(temp.path / "overlay");
            require(refuses_start([&] { World altered(wrong, World::Open::play); }) &&
                    refuses_start([&] { World altered(overlay, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == before, "same protection with an empty WAL");
            World imported(reopen, *prepared, World::Open::existing);
            const auto second = imported.export_to(temp.path / "second");
            require(imported.void_preset() == empty && imported.flat_biome() == c.flat_biome &&
                    second.experiment && second.experiment->name == name &&
                    second.experiment->fingerprint == prepared->fingerprint(), "immediate second export retains the selection");
        }
    }
}

CIRCUIT_TEST("malformed built-in pack metadata and forged stack fingerprints cannot start even without a journal") {
    for (const bool recent : {false, true}) {
        const auto* jar = official_jar(recent ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        auto c = app::parse_config("builtin-pack=trade_rebalance\ngame-rule.spawnChunkRadius=0\n");
        c.version = recent ? "java-1.21.8" : "java-1.21.4";
        c.packs.vanilla_jar = jar;
        const auto data = app::load_world_data(c);
        const auto base = anvil_checkpoint(c, 0);
        const auto metadata = [&](std::string_view pack, std::string_view fingerprint, std::string_view biome, bool typed) {
            protocol::Writer w;
            w.varint(7).i32(c.floor_y).i32(0).i32(c.floor_y).i32(0).i64(1).i32(1000)
                .string(fingerprint, 64).boolean(typed).varint(0).string(biome, 64).string(pack, 64);
            return w.take();
        };
        const auto& fingerprint = data->fingerprint();
        const auto valid = metadata(c.builtin_pack, fingerprint, "minecraft:plains", true);
        const auto verify = [&](protocol::Bytes bytes, bool valid_record) {
            Temp temp;
            c.world = temp.path;
            auto snapshot = base;
            snapshot.extras["circuit:server"] = std::move(bytes);
            write_snapshot(c, std::move(snapshot));
            storage::PosixFilesystem fs;
            const auto before = fs.read_file(c.world / "manifest").value();
            const bool refused = refuses_start([&] { World w(c, *data, World::Open::play); });
            require(refused != valid_record && (valid_record || fs.read_file(c.world / "manifest").value() == before),
                    "validate the entire descriptor before publishing a generation");
        };
        verify(valid, true);
        verify(metadata(c.builtin_pack, std::string(64, '0'), "minecraft:plains", true), false);
        verify(metadata(c.builtin_pack, fingerprint, "minecraft:desert", true), false);
        verify(metadata(c.builtin_pack, fingerprint, "minecraft:plains", false), false);
        for (const auto* pack : {"", "minecraft:trade_rebalance", "unknown", "redstone_experiments"})
            verify(metadata(pack, fingerprint, "minecraft:plains", true), false);
        auto tail = valid;
        tail.pop_back();
        verify(tail, false);
        tail.resize(valid.size() - c.builtin_pack.size() - 1);
        verify(tail, false);
        tail = valid;
        tail.push_back(std::byte{});
        verify(tail, false);
    }
}

CIRCUIT_TEST("Anvil forced chunks survive immediate export and load existing and missing columns on the first tick") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto source = temp.path / "source";
        server::anvil::ExportOptions options;
        options.forced_chunks = {{-32, 32}, {0, 0}, {63, -65}};
        export_marked_columns(c, source, options);
        const auto report = app::import_from(c, data, source, false);
        require(report.forced_chunks == options.forced_chunks && report.chunks == 2, "keep marks without fabricating terrain");
        const std::vector<Ticket> expected{{1000, {-32, 32}, 0, TicketType::forced, 31, 0, level},
                                           {1001, {}, 0, TicketType::forced, 31, 0, level},
                                           {1002, {63, -65}, 0, TicketType::forced, 31, 0, level}};
        {
            World reader(c, data, World::Open::existing);
            const auto before = reader.engine().dump();
            require(before.tickets == expected && reader.next_ticket() == 1003, "counter stored at conversion time");
            require(before.overworld().chunks.size() == 2 && saved_column(before, {}).level == ChunkLevel::unloaded,
                    "import keeps columns asleep");
            check_delays(before, 100);
            const auto copy = temp.path / "copy";
            reader.export_to(copy);
            const auto result = server::anvil::import_world(copy, c.bundle()).value();
            require(result.report.forced_chunks == options.forced_chunks && result.state.tickets.empty() &&
                    reader.engine().dump() == before, "read-only export preserves marks independently of runtime IDs");
        }
        World played(c, data, World::Open::play);
        require(played.session_state().tickets == expected, "marks are visible before the first command batch");
        played.advance();
        const auto live = played.engine().dump();
        require(live.tickets == expected && live.overworld().chunks.size() == 75, "three disjoint forced footprints");
        check_delays(live, 101);
        for (const auto center : options.forced_chunks) {
            require(saved_column(live, center).level == ChunkLevel::entity_ticking &&
                    saved_column(live, {center.x, center.z + 1}).level == ChunkLevel::block_ticking &&
                    saved_column(live, {center.x, center.z + 2}).level == ChunkLevel::border, "load both rings");
        }
    }
}

CIRCUIT_TEST("Anvil forced chunks export the replayed permanent selection without transient tickets or duplicate positions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("log-sync-ticks=1\n");
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        auto snapshot = anvil_checkpoint(c, 100, 4, 1, 1010);
        snapshot.state.tickets = {{1, {}, 0}, {1000, {7, -1}, 0}, {1001, {3, -1}, 0}, {1002, {4, -1}, 1},
                                  {1003, {5, -1}, 0, TicketType::forced, 32}, {1004, {6, -1}, 0, TicketType::forced, 31, 200},
                                  {1005, {8, -1}, 0, TicketType::portal, 30, 300},
                                  {1006, {9, -1}, 0, TicketType::player_loading}};
        write_snapshot(c, std::move(snapshot));
        {
            World world(c, data, World::Open::play);
            world.commands().admit(RemoveTicket{1001}).value();
            world.commands().admit(ticket(1010, {7, -1}, 0)).value();
            world.commands().admit(ticket(1011, {-3, 5}, 0)).value();
            world.advance();
        }
        const auto destination = temp.path / "copy";
        World reader(c, data, World::Open::existing);
        const auto before = reader.engine().dump();
        const auto report = reader.export_to(destination);
        const auto result = server::anvil::import_world(destination, c.bundle()).value();
        require(result.report.forced_chunks == std::vector<ChunkPos>{{-3, 5}, {7, -1}}, "sorted marks after journal replay");
        require(std::ranges::any_of(report.notes, [](const auto& note) { return note.contains("tickets"); }),
                "report durable tickets without an Anvil representation");
        require(reader.engine().dump() == before, "export leaves the live ticket set intact");
    }
}

CIRCUIT_TEST("Anvil forced chunks exclude old untyped tickets even before startup cleanup runs") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int version : {1, 2}) {
            Temp temp;
            app::Config c;
            c.version = game;
            c.world = temp.path / "world";
            const auto data = server::load_server_data(c.bundle(), {}).value();
            old_server_world(c, version, 1010);
            const auto copy = temp.path / "copy";
            World reader(c, data, World::Open::existing);
            require(reader.engine().dump().tickets.size() == 1, "the historical log has a ticket");
            reader.export_to(copy);
            require(!std::filesystem::exists(copy / "data" / "chunks.dat"), "no legacy session mark in the export");
        }
    }
}

CIRCUIT_TEST("Anvil forced chunks seed the clean stop selection and its fallback before local commands run") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("allow-local-commands=true\nonline-mode=false\nlog-sync-ticks=1\n");
        c.version = game;
        c.world = temp.path / "world";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        const auto source = temp.path / "source";
        server::anvil::ExportOptions options;
        options.forced_chunks = {{0, 0}};
        export_marked_columns(c, source, options);
        app::import_from(c, data, source, false);
        {
            World played(c, data, World::Open::play);
            played.commands().admit(RemoveTicket{1000}).value();
            played.commands().admit(ticket(1001, {1, 0}, 0)).value();
            played.advance();
            // The first becomes the fallback once both were read back.
            played.save(1002, World::SavePoint::checkpoint, false);
            played.finish_check();
            played.save(1002, World::SavePoint::shutdown, false);
            played.finish_check();
        }
        // A repeated final command restores the imported selection on 1.21.4.
        // The preceding checkpoint on 1.21.8 already has the replacement.
        const std::vector<ChunkPos> expected{{c.bundle().data_version == 4189 ? 0 : 1, 0}};
        for (bool fallback : {false, true}) {
            if (fallback) damage_latest_generation(c.world);
            const auto copy = temp.path / (fallback ? "fallback" : "clean");
            {
                World reader(c, data, World::Open::existing);
                require(reader.next_ticket() == 1002, "ticket IDs are not reused after shutdown");
                reader.export_to(copy);
            }
            const auto exported = server::anvil::import_world(copy, c.bundle()).value();
            require(exported.report.forced_chunks == expected, "export the durable version-specific marks");
        }
    }
}

std::size_t terrain_files(const app::Config& c) {
    std::size_t count{};
    for (const auto& entry : std::filesystem::directory_iterator(c.world)) {
        const auto& path = entry.path();
        if (path.filename().string().starts_with("col-") && path.extension() == ".bin") ++count;
    }
    return count;
}

CIRCUIT_TEST("density worlds pin the pack and reconstruct untouched columns across a region seam and a restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.save();
        auto c = app::parse_config(
            "level-type=lab:hollow\ngenerate-structures=false\nlog-sync-ticks=1\nlevel-seed=7314\n"
            "omit-pristine-columns=true\ngame-rule.spawnChunkRadius=0\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "world";
        c.version = game;
        constexpr BlockPos seam{511, 47, -1}, east{512, 47, -1};
        const auto column = [](World& w, BlockPos p) {
            for (int y = -64; y <= 319; ++y) {
                p.y = y;
                const bool solid = y < 48 && !(y >= -23 && y < -7) && !(y >= 12 && y <= 20);
                require(w.engine().block(level, p) == (solid ? blocks::stone() : blocks::air()), "exact signed layer");
            }
        };
        WorldDump expected;
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{.5, 48., .5}, "the first nonpositive surface cell is free");
            w.commands().admit(ticket(1000, chunk_of(seam), 0)).value();
            w.advance();
            w.save(1100);
            column(w, seam);
            column(w, east);
            require(terrain_files(c) == 0, "no unmodified column needs a body");
            w.commands().admit(place(seam, blocks::air())).value();
            w.advance();
            w.save(1100);
            require(terrain_files(c) == 1, "removing one surface block persists exactly one column");
            w.commands().admit(ticket(1101, {-32, 1}, 0)).value();
            w.advance();
            expected = w.engine().dump();
        }
        auto implicit = c;
        implicit.density_preset.clear();
        {
            World w(implicit, World::Open::existing);
            require(w.engine().dump() == expected, "the replay of a new column uses the saved preset");
            require(w.engine().block(level, seam) == blocks::air(), "an edited surface stays edited");
            column(w, east);
            column(w, {-512, 0, 16});
            const auto target = tmp.path / "export";
            const auto report = w.export_to(target);
            server::anvil::ImportOptions flat;
            flat.read_flat_biome = true;
            require(report.chunks && std::filesystem::exists(target / "datapacks" / pack.root.filename() / pack.shape) &&
                    !server::anvil::import_world(target, implicit.bundle(), flat), "the saved preset cannot export as flat");
        }
        storage::PosixFilesystem fs;
        const auto before = fs.read_file(c.world / "manifest").value();
        auto bad = c;
        bad.density_preset = "lab:other";
        require(refuses_start([&] { World w(bad, World::Open::play); }), "cannot swap presets on restart");
        bad = implicit;
        bad.packs.packs.clear();
        require(refuses_start([&] { World w(bad, World::Open::play); }), "cannot reopen without the original pack");
        pack.replace(pack.shape, R"("argument":48)", R"("argument":47)");
        pack.save();
        require(refuses_start([&] { World w(c, World::Open::play); }), "do not apply changed terrain before replay");
        pack.replace(pack.shape, R"("argument":47)", R"("argument":48)");
        pack.files[pack.shape] += " ";
        pack.save();
        require(refuses_start([&] { World w(implicit, World::Open::play); }) &&
                fs.read_file(c.world / "manifest").value() == before, "even a byte-only pack change cannot republish");
        pack.files[pack.shape].pop_back();
        pack.save();
        World w(c, World::Open::existing);
        require(w.engine().dump() == expected, "original data restores the untouched history");
    }
}

CIRCUIT_TEST("density world selection refuses conflicts and unsupported spatial graphs before any checkpoint") {
    for (auto extra : {"floor-y=-64", "level-type=lab:other", "level-type=minecraft:flat", "generate-structures=true",
                       "generator-settings={}", "builtin-pack=trade_rebalance"}) {
        require(refuses_start([&] {
            (void)app::parse_config(std::string("level-type=lab:hollow\ndata-pack=sample\n") + extra + "\n").bundle();
        }), extra);
    }
    for (auto id : {"lab:hollow", ":hollow", "minecraft:overworld", "hollow", "test:../escape"})
        require(refuses_start([&] { (void)app::parse_config(std::string("level-type=") + id + "\n").bundle(); }),
                "valid custom preset name and pack required");
    Temp tmp;
    DensityPack pack;
    auto c = app::parse_config("data-pack=" + pack.root.string() + "\nlevel-type=lab:hollow\n");
    c.world = tmp.path / "world";
    pack.replace(pack.gradient, "minecraft:y_clamped_gradient", "minecraft:noise");
    pack.save();
    require(refuses_start([&] { World w(c, World::Open::play); }) && !std::filesystem::exists(c.world / "manifest"),
            "no fallback to a flat world on an unsupported function");
}

CIRCUIT_TEST("density worlds recover multiple original surface materials without overwriting a modified column") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})",
                     R"({"type":"minecraft:condition",
                         "if_true":{"type":"minecraft:stone_depth","surface_type":"floor","offset":0,
                                    "add_surface_depth":false,"secondary_depth_range":0},
                         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:granite"}}})");
        pack.save();
        auto c = app::parse_config(
            "level-type=lab:hollow\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1\nlevel-seed=-423189\n"
            "omit-pristine-columns=true\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        c.world = tmp.path / "terrain";
        constexpr BlockPos edge{-513, 47, -1};
        const auto observe = [&](World& w, int x, bool broken) {
            for (int y : {-64, -25, -24, -23, -7, 10, 11, 12, 21, 46, 47, 48}) {
                const bool top = y == -24 || y == 11 || y == 47;
                const bool air = y == -23 || y == 12 || y == 48 || (y == 47 && broken);
                const auto expected = air ? blocks::air() : top ? registry_block("granite") : blocks::stone();
                require(w.engine().block(level, {x, y, -1}) == expected, "same ceiling, cavity and floor boundaries");
            }
        };
        {
            World w(c, World::Open::play);
            w.commands().admit(ticket(1000, chunk_of(edge), 0)).value();
            w.advance();
            observe(w, edge.x, false);
            observe(w, edge.x + 1, false);
            w.save(1100);
            require(terrain_files(c) == 0, "original surface stays shared");
            w.commands().admit(place(edge, blocks::air())).value();
            w.advance();
            w.save(1101);
            require(terrain_files(c) == 1, "only the missing surface cell needs an individual column");
        }
        c.density_preset.clear();
        World again(c, World::Open::existing);
        observe(again, edge.x, true);
        observe(again, edge.x + 1, false);
    }
}

CIRCUIT_TEST("density metadata rejects corrupt names, incompatible prefixes and a different spawn without publication") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DensityPack pack;
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\ngame-rule.spawnChunkRadius=0\ndata-pack=" +
                                   pack.root.string() + "\n");
        c.version = game;
        storage::PosixFilesystem fs;
        for (int variant = 0; variant != 8; ++variant) {
            Temp tmp;
            c.world = tmp.path;
            { World initial(c, World::Open::play); }
            {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id));
                auto saved = dir.recover().value().value().checkpoint;
                auto& bytes = saved.extras.at("circuit:server");
                protocol::Writer prefix;
                prefix.varint(14).string("lab:hollow", 256);
                const auto header = prefix.take();
                const auto offset = header.size();
                require(bytes.size() >= offset + 17 && std::ranges::equal(header, std::span(bytes).first(offset)) &&
                        bytes[offset] == std::byte{5}, "the original saved preset wraps a version 5 column");
                switch (variant) {
                case 0: bytes.resize(1); break;
                case 1: bytes.resize(offset); break;
                case 2: bytes[2] = std::byte{'/'}; break;
                case 3: bytes[2] = std::byte{'x'}; break;
                case 4: bytes[offset] = std::byte{13}; break;
                case 5: bytes[offset] = std::byte{14}; break;
                case 6: bytes[offset + 8] = std::byte{1}; break;
                case 7: bytes.push_back(std::byte{}); break;
                }
                dir.checkpoint_columns(std::move(saved)).value();
            }
            const auto manifest = fs.read_file(c.world / "manifest").value();
            auto implicit = c;
            implicit.density_preset.clear();
            require(refuses_start([&] { World invalid(implicit, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == manifest, "a malformed preset cannot publish a new save");
        }
    }
}

CIRCUIT_TEST("structure prefix replay retains disabled overrides and rejects invalid spatial modes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned mode : {0u, 1u, 2u, 3u, 4u, 255u, 256u, 257u}) {
        Temp temp;
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\nomit-pristine-columns=false\n");
        c.version = game;
        c.world = temp.path;
        storage::PosixFilesystem fs;
        { World w(c, World::Open::play); }
        // Mode 3 also needs a named spatial generator. Test that constraint
        // separately from its mandatory generate flag and zero set count.
        protocol::Writer header;
        const bool has_name = mode == 0 || mode == 2 || mode == 257;
        header.varint(26).boolean(mode >= 3 && mode != 256)
              .u8(static_cast<std::uint8_t>(mode >= 256 ? 3 : mode)).varint(has_name ? 1 : 0);
        if (has_name) header.string("lab:frame", max_storage_id_bytes);
        const auto prefix = header.take();
        {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(portal_rules), c.entity_namespace);
            auto saved = dir.recover().value().value().checkpoint;
            auto& original = saved.extras.at("circuit:server");
            original.insert(original.begin(), prefix.begin(), prefix.end());
            dir.checkpoint_columns(std::move(saved)).value();
        }
        if (mode >= 3) {
            const auto manifest = fs.read_file(c.world / "manifest").value();
            require(refuses_start([&] { World denied(c, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == manifest,
                    "invalid mode or misplaced stage cannot commit a replacement");
            continue;
        }
        WorldDump expected;
        {
            World w(c, World::Open::play);
            w.save(1000);
            w.commands().admit(AddTicket{1001, {1, 1}, 0, TicketType::unknown, 33}).value();
            w.advance();
            expected = w.engine().dump();
        }
        {
            World replay(c, World::Open::existing);
            require(replay.engine().dump() == expected, "disabled inherited, scalar and list modes survive replay");
        }
        storage::WorldDirectory dir(fs, c.world, c.version, std::string(portal_rules), c.entity_namespace);
        const auto recovered = dir.recover().value().value();
        const auto& encoded = recovered.checkpoint.extras.at("circuit:server");
        require(encoded.size() > prefix.size() && std::ranges::equal(prefix, std::span(encoded).first(prefix.size())) &&
                !recovered.inputs.empty(), "old modes keep both their original bytes and a journal tail");
    }
}

void retained_work(bool structures) {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        test::jigsaw::spatial(pack, bundle);
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=543209\ngame-rule.spawnChunkRadius=0\n"
            "omit-pristine-columns=false\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.generate_structures = structures;
        c.version = game;
        c.world = tmp.path;
        const auto data = app::load_world_data(c);
        { World w(c, *data, World::Open::play); }
        storage::PosixFilesystem fs;
        constexpr ChunkPos pos{2, 1};
        using namespace structure_fixture;
        auto root = unfinished(bundle, pos);
        root.set("structures", index(pos, false));
        root.set("Status", Tag::string("minecraft:initialize_light"));
        root.set("fluid_ticks", Tag::list(TagType::compound)).push(Tag::compound());
        const auto original = PendingStructureColumn::read(bundle, level, pos, bytes(root)).value();
        {
            storage::WorldDirectory dir(fs, c.world, game, std::string(portal_rules), c.entity_namespace);
            auto saved = dir.recover().value().value().checkpoint;
            saved.state.level(level).pending_structures.emplace(pos, original);
            dir.checkpoint_columns(std::move(saved)).value();
        }
        const auto manifest = fs.read_file(c.world / "manifest").value();
        require(refuses_start([&] { World w(c, *data, World::Open::prepare); }), "cannot resume the saved tick");
        World read(c, *data, World::Open::existing);
        require(read.engine().dump().overworld().pending_structures.at(pos) == original &&
                fs.read_file(c.world / "manifest").value() == manifest, "conversion still sees the original work");
    }
}

CIRCUIT_TEST("live structure activation refuses retained queues before the first ticket") {
    retained_work(true);
}

CIRCUIT_TEST("live activation without a structure program refuses pending columns") {
    retained_work(false);
}

CIRCUIT_TEST("spatial structure origins cross saves and Anvil before their first live activation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool staged : {false, true}) {
        Temp tmp;
        DensityPack pack;
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        test::jigsaw::spatial(pack, bundle);
        if (staged) {
            // A wet source goes through the structure step even when this
            // particular marker stands above the configured water line.
            pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":0)");
            pack.save();
        }
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=543209\ngame-rule.spawnChunkRadius=0\n"
            "generate-structures=true\nomit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" +
            pack.root.string() + "\n");
        c.version = game;
        c.world = tmp.path / "first";
        const auto data = app::load_world_data(c);
        const auto exported = tmp.path / "export";
        constexpr ChunkPos west{1, 1}, east{2, 1};
        constexpr BlockPos marker{31, 48, 17}, origin{32, 47, 16};
        WorldDump initial, edited;
        {
            World w(c, *data, World::Open::play);
            w.commands().admit(AddTicket{1000, west, 0, TicketType::unknown, 33}).value();
            w.advance();
            require(!w.engine().block(level, marker).value().is_air() &&
                    w.engine().block(level, origin) == std::unexpected(ErrorCode::unloaded_chunk),
                    "only the adjacent column is live");
            w.commands().admit(place(marker, blocks::glass())).value();
            w.advance();
            w.save(1100);
            initial = w.engine().dump();
            const auto& pending = initial.overworld().pending_structures.at(east);
            require(pending.structures().start("lab:frame") && saved_column(initial, west).structures,
                    "the original start and the clipped edit are both durable");
        }
        auto bare = c;
        bare.generate_structures.reset();
        bare.density_preset.clear();
        {
            World w(bare, *data, World::Open::existing);
            require(w.engine().dump() == initial && w.export_to(exported).chunks,
                    "read-only conversion retains a dormant origin");
        }
        auto wrong = bare;
        wrong.generate_structures = false;
        require(refuses_start([&] { World w(wrong, *data, World::Open::play); }),
                "an explicit generator conflict cannot discard saved structures");
        {
            World w(bare, *data, World::Open::play);
            w.commands().admit(AddTicket{1101, east, 0, TicketType::unknown, 33}).value();
            w.advance();
            edited = w.engine().dump();
            require(!edited.overworld().pending_structures.contains(east) &&
                    saved_column(edited, east).structures.start("lab:frame") &&
                    w.engine().block(level, origin).value() != blocks::stone(), "resume before journal commit");
        }
        {
            World replay(bare, *data, World::Open::existing);
            require(replay.engine().dump() == edited, "history replay selects the same spatial program");
        }

        c.world = tmp.path / "import";
        const auto imported = app::import_from(c, *data, exported, false);
        require(imported.structures.generate && imported.seed == test::jigsaw::seed, "original policy and seed");
        {
            World w(c, *data, World::Open::play);
            require(w.engine().dump().overworld().pending_structures.at(east) ==
                    initial.overworld().pending_structures.at(east), "Anvil preserves the exact pending origin");
            w.commands().admit(AddTicket{1501, east, 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1502, west, 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, marker) == blocks::glass() &&
                    saved_column(w.engine().dump(), east).structures == saved_column(edited, east).structures,
                    "activation order leaves the prior edit untouched");
        }
        const auto manifest = c.world / "manifest";
        storage::PosixFilesystem fs;
        const auto before = fs.read_file(manifest).value();
        pack.files[test::jigsaw::pool_name] += " ";
        pack.save();
        require(refuses_start([&] { World w(c, World::Open::play); }) && fs.read_file(manifest).value() == before,
                "a changed pool cannot claim the saved origin or commit a replacement");
    }
}

CIRCUIT_TEST("spatial worlds apply seeded noise before a seam is first reached through the journal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.spatial();
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=835017\ngame-rule.spawnChunkRadius=0\n"
                                   "log-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "world";
        c.version = game;
        const auto check = [](World& w, int x, int z, int top) {
            for (int y = -64; y < 320; ++y)
                require(w.engine().block(level, {x, y, z}) == (y < top ? blocks::stone() : blocks::air()),
                        "exact observed transition between stone and air");
        };
        WorldDump expected;
        constexpr BlockPos edit{4095, 107, 0};
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{.5, 131., .5}, "surface above the origin");
            w.commands().admit(AddTicket{1000, {255, 0}, 0, TicketType::unknown, 33}).value();
            w.advance();
            check(w, 4095, 0, 108);
            w.commands().admit(place(edit, blocks::air())).value();
            w.advance();
            w.save(1100);
            w.commands().admit(AddTicket{1101, {256, 0}, 0, TicketType::unknown, 33}).value();
            w.advance();
            check(w, 4096, 0, 133);
            expected = w.engine().dump();
        }
        c.seed = 5;
        c.density_preset.clear();
        {
            World w(c, World::Open::existing);
            require(w.seed() == 835017 && w.engine().dump() == expected, "checkpoint seed precedes journal generation");
            check(w, 4095, 0, 107);
            check(w, 4096, 0, 133);
            const auto target = tmp.path / "export";
            const auto report = w.export_to(target);
            server::anvil::ImportOptions flat;
            flat.read_flat_biome = true;
            require(report.chunks && std::filesystem::exists(target / "datapacks" / pack.root.filename() / pack.ridge) &&
                    !server::anvil::import_world(target, c.bundle(), flat), "noise preset cannot export as flat");
        }
        storage::PosixFilesystem fs;
        const auto manifest = fs.read_file(c.world / "manifest").value();
        auto bad = c;
        bad.explicit_floor = true;
        require(refuses_start([&] { World w(bad, World::Open::play); }), "reject a conflicting floor");
        bad = c;
        bad.packs.packs.clear();
        require(refuses_start([&] { World w(bad, World::Open::play); }), "a spatial generator needs its original pack");
        pack.files[pack.ridge] += ' ';
        pack.save();
        require(refuses_start([&] { World w(c, World::Open::play); }) &&
                fs.read_file(c.world / "manifest").value() == manifest, "a changed pack cannot overwrite the save");
    }
}

CIRCUIT_TEST("spatial worlds select the highest surface above caves and reject unsupported settings at startup") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DensityPack pack;
        pack.spatial();
        pack.files.erase(pack.ridge);
        pack.files["data/lab/worldgen/noise/border.json"] = R"({"firstOctave":-4,"amplitudes":[0,1,0.25,0,0]})";
        pack.files[pack.shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:interpolated",
            "argument":{"type":"minecraft:add","argument1":{"type":"minecraft:noise","noise":"lab:border",
                "xz_scale":0.625,"y_scale":0.75},"argument2":"lab:y"}}})";
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=-1840961412\ngame-rule.spawnChunkRadius=0\n"
                                   "data-pack=" + pack.root.string() + "\n");
        c.version = game;
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{.5, 149., .5}, "spawn above the highest island");
            w.commands().admit(AddTicket{1000, {}, 0, TicketType::unknown, 33}).value();
            w.advance();
            for (int y = -64; y < 320; ++y) {
                const bool solid = y < 113 || (120 <= y && y < 136) || (144 <= y && y < 149);
                require(w.engine().block(level, {0, y, 0}) == (solid ? blocks::stone() : blocks::air()),
                        "signed seed and trilinear interpolation retain two air cavities");
            }
        }
        const auto original = pack.files;
        for (const auto& [key, pattern, replacement] : {
                 std::tuple{pack.settings, "minecraft:stone", "minecraft:water"},
                 std::tuple{pack.settings, R"("sequence":[])", R"("sequence":[{}])"},
                 std::tuple{pack.settings, R"("size_horizontal":1)", R"("size_horizontal":3)"},
                 std::tuple{pack.shape, "lab:border", "lab:absent"},
                 std::tuple{pack.gradient, R"("from_value":1.5)", R"("from_value":-9)"},
                 std::tuple{pack.gradient, R"("to_value":-1.5)", R"("to_value":9)"}}) {
            pack.files = original;
            pack.replace(key, pattern, replacement);
            pack.save();
            require(refuses_start([&] { World w(c, World::Open::play); }), "unsupported or unsafe spatial materialization");
        }
    }
}

CIRCUIT_TEST("built-in noise columns omit clean terrain, keep a single edit and reopen through Anvil") {
    for (int version : {769, 772}) {
        const auto* jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        Temp tmp;
        DensityPack pack;
        pack.files.erase(pack.settings);
        pack.files.erase(pack.shape);
        pack.files.erase(pack.gradient);
        pack.replace(pack.preset, "lab:hollow", "minecraft:overworld");
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
                                   "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=416207\n"
                                   "game-rule.spawnChunkRadius=0\nomit-pristine-columns=true\nlog-sync-ticks=1\n"
                                   "vanilla-server-jar=" + jar + "\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "native";
        c.version = version == 769 ? "java-1.21.4" : "java-1.21.8";
        constexpr BlockPos west{4095, 300, 64}, east{4096, 300, 64};
        const auto visit = [](World& w, std::uint32_t id, BlockPos pos) {
            w.commands().admit(AddTicket{id, chunk_of(pos), 0, TicketType::unknown, 33}).value();
            w.advance();
        };
        const auto output = tmp.path / "java";
        WorldDump expected;
        {
            World w(c, World::Open::play);
            visit(w, 1000, west);
            require(w.engine().block(level, west) == blocks::air(), "high air over the sampled terrain");
            w.save(1100);
            require(terrain_files(c) == 0, "a regenerated column has no body");
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            w.save(1101);
            require(terrain_files(c) == 1, "only the edited column is materialized");
            visit(w, 1102, east);
            expected = w.engine().dump();
        }
        {
            auto reopen = c;
            reopen.density_preset.clear();
            reopen.seed = 1;
            World w(reopen, World::Open::existing);
            require(w.seed() == 416207 && w.engine().dump() == expected, "journal uses the saved seed and settings");
            require(w.export_to(output).chunks == 2, "both columns are present in Anvil");
        }
        c.world = tmp.path / "back";
        const auto data = app::load_world_data(c);
        const auto imported = app::import_from(c, *data, output, false);
        require(imported.chunks == 2 && imported.seed == 416207, "import the external preset with named settings");
        c.density_preset.clear();
        c.omit_pristine_columns = false;
        World w(c, World::Open::play);
        visit(w, 2200, west);
        visit(w, 2201, east);
        require(w.engine().block(level, west) == blocks::glass() && w.engine().block(level, east) == blocks::air(),
                "the high edit survived and the neighbouring column stayed pristine");
        visit(w, 2202, {4112, 300, 64});
        const auto base = w.engine().block(level, {4112, -64, 64}).value();
        require(!base.is_air() && !base.is_unloaded(), "new exploration reached bedrock");
    }
}

CIRCUIT_TEST("multi-dimension noise survives native omission, a journal-only load and an Anvil round trip") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.dimensions();
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
                                   "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=7654321\n"
                                   "game-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "native";
        c.version = game;
        const auto output = tmp.path / "java";
        constexpr auto below = DimensionId::the_nether, outer = DimensionId::the_end;
        constexpr BlockPos west{-544, 0, 560}, east{-528, 0, 560};
        const auto visit = [](World& w, std::uint32_t first, BlockPos pos) {
            for (auto dimension : contracts::level_order)
                w.commands().admit(AddTicket{first++, chunk_of(pos), 0, TicketType::unknown, 33}, dimension).value();
            w.advance();
        };
        WorldDump expected;
        {
            World w(c, World::Open::play);
            visit(w, 1000, west);
            const auto rock = w.engine().block(below, west).value();
            const auto island = w.engine().block(outer, west).value();
            require(w.engine().block(level, west) == blocks::stone() && !rock.is_air() && !island.is_air() &&
                    !rock.is_unloaded() && !island.is_unloaded() && rock != island, "dimension columns were generated");
            w.save(1100);
            require(terrain_files(c) == 0, "all three profiles use pristine omission");
            w.commands().admit(place(west, blocks::glass()), below).value();
            w.advance();
            w.save(1101);
            require(terrain_files(c) == 1, "only the changed Nether chunk needs a column file");
            visit(w, 1102, east);
            expected = w.engine().dump();
        }
        {
            auto reopen = c;
            reopen.density_preset.clear();
            reopen.seed = 83;
            World w(reopen, World::Open::existing);
            require(w.seed() == 7654321 && w.engine().dump() == expected, "the journal uses the saved dimension profiles");
            require(w.export_to(output).chunks == 6, "Anvil includes both positions in every dimension");
        }
        c.world = tmp.path / "back";
        const auto data = app::load_world_data(c);
        const auto imported = app::import_from(c, *data, output, false);
        require(imported.chunks == 6 && imported.seed == 7654321, "import the original profiles");
        c.density_preset.clear();
        c.omit_pristine_columns = false;
        {
            World w(c, World::Open::play);
            visit(w, 2200, west);
            visit(w, 2203, east);
            constexpr BlockPos fresh{-512, 0, 560};
            visit(w, 2206, fresh);
            require(w.engine().block(below, west) == blocks::glass() &&
                    w.engine().block(level, west) == blocks::stone(), "the edit belongs to the original dimension");
            for (auto dimension : contracts::level_order)
                require(w.engine().block(dimension, fresh) == state_at(expected, east, dimension) &&
                        w.engine().block(dimension, fresh) == w.engine().block(dimension, east),
                        "new exploration uses the saved dimension profile");
        }
    }
}

CIRCUIT_TEST("legacy random terrain regenerates pristine columns with the retained pack and seed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.legacy_dimensions();
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
                                   "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=411309\n"
                                   "game-rule.spawnChunkRadius=0\nomit-pristine-columns=true\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "native";
        c.version = game;
        WorldDump expected;
        {
            World w(c, World::Open::play);
            std::uint32_t id = 1000;
            for (auto dim : contracts::level_order) {
                for (auto pos : {ChunkPos{9, -2}, ChunkPos{8, -2}})
                    w.commands().admit(AddTicket{id++, pos, 0, TicketType::unknown, 33}, dim).value();
            }
            w.advance();
            w.save(1100);
            require(terrain_files(c) == 0, "noise, blend and surface columns are reconstructible");
            expected = w.engine().dump();
        }
        c.seed = 77;
        c.density_preset.clear();
        c.omit_pristine_columns = false;
        World w(c, World::Open::existing);
        require(w.seed() == 411309 && w.engine().dump() == expected, "reopening reproduces the original terrain");
    }
}
CIRCUIT_TEST("spatial worlds restore pristine columns from the original pack while edits and later journal loads survive") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.spatial();
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=835017\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "world";
        c.version = game;
        WorldDump expected;
        constexpr BlockPos east{4096, 132, 0}, west{4095, 107, 0}, remote{-8234, 169, 7315};
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1001, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, east) == blocks::stone() && w.engine().block(level, west) == blocks::stone(),
                    "two adjacent surfaces exist");
            w.save(1100);
            require(terrain_files(c) == 0, "no unmodified spatial column files");
            w.commands().admit(place(east, blocks::air())).value();
            w.advance();
            w.save(1101);
            require(terrain_files(c) == 1, "a single hole owns one file");
            w.commands().admit(AddTicket{1102, chunk_of(remote), 0, TicketType::unknown, 33}).value();
            w.advance();
            expected = w.engine().dump();
        }
        c.density_preset.clear();
        c.omit_pristine_columns = false;
        c.seed = 55;
        storage::PosixFilesystem fs;
        const auto before = fs.read_file(c.world / "manifest").value();
        auto bad = c;
        bad.packs.packs.clear();
        require(refuses_start([&] { World w(bad, World::Open::play); }), "missing pack blocks compact recovery");
        pack.files[pack.ridge].push_back(' ');
        pack.save();
        require(refuses_start([&] { World w(c, World::Open::play); }) &&
                fs.read_file(c.world / "manifest").value() == before, "pack mismatch leaves both checkpoints intact");
        pack.files[pack.ridge].pop_back();
        pack.save();
        {
            World w(c, World::Open::existing);
            require(w.seed() == 835017 && w.engine().dump() == expected, "same state after disabling omission");
            require(w.engine().block(level, east) == blocks::air() && w.engine().block(level, west) == blocks::stone() &&
                    w.engine().block(level, remote) == blocks::stone(), "edited, pristine and journal-only surfaces");
        }
    }
}

CIRCUIT_TEST("a world keeps the generator revision it was created with, and one without a saved revision the original") {
    using server::GeneratorRevision;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.spatial();
        // The order of the leaves decides where the vines hang.
        pack.files["data/lab/worldgen/configured_feature/vines.json"] = R"({"type":"minecraft:tree","config":{
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_log"}},
            "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves"}},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":7,"height_rand_a":0,"height_rand_b":0},
            "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
            "minimum_size":{"type":"minecraft:two_layers_feature_size"},
            "decorators":[{"type":"minecraft:leave_vine","probability":0.5}]}})";
        pack.files["data/lab/worldgen/placed_feature/vines.json"] = R"({"feature":"lab:vines","placement":[
            {"type":"minecraft:fixed_placement","positions":[[6,250,6],[38,250,6]]}]})";
        pack.replace(pack.plains, "[[],[],[],[],[],[],[],[],[],[],[]]", R"([[],[],[],[],[],[],[],[],[],["lab:vines"],[]])");
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns + "\nlevel-type=lab:hollow\nlevel-seed=835017\nplayer-rules=v15\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=false\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "world";
        c.version = game;
        const auto& bundle = c.bundle();
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
        const auto field = [&](GeneratorRevision revision) {
            return server::read_spatial_preset(bundle, packs, "lab:hollow", 835017, true, gameplay::ClimateTies::column,
                                               false, revision).value();
        };
        const std::array fields{field(GeneratorRevision::original), field(GeneratorRevision::official)};
        // The blocks around the tree of one column, of a generator or a world.
        const auto crown = [&](int column, auto&& block) {
            std::vector<BlockState> blocks;
            for (int y = 248; y < 262; ++y) for (int z = 2; z < 11; ++z) for (int x = 2; x < 11; ++x)
                blocks.push_back(block(BlockPos{column * 16 + x, y, z}));
            return blocks;
        };
        const auto grown = [&](GeneratorRevision revision, int column) {
            const auto& terrain = *fields[static_cast<std::size_t>(revision)];
            const auto cells = terrain.column({column, 0});
            return crown(column, [&](BlockPos p) {
                return terrain.palette()[cells[static_cast<std::size_t>((p.y - bundle.world.min_y) * 256 + p.z * 16 + p.x % 16)]];
            });
        };
        require(grown(GeneratorRevision::original, 0) != grown(GeneratorRevision::official, 0) &&
                grown(GeneratorRevision::original, 2) != grown(GeneratorRevision::official, 2), "the revisions differ");
        const auto visit = [&](World& w, int column) {
            w.commands().admit(AddTicket{1000u + static_cast<unsigned>(column), {column, 0}, 0, TicketType::unknown, 33}).value();
            w.advance();
            return crown(column, [&](BlockPos p) { return w.engine().block(level, p).value(); });
        };
        storage::PosixFilesystem fs;
        const auto rewrite = [&](auto change) {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(portal_rules), c.entity_namespace);
            auto saved = dir.recover().value().value().checkpoint;
            change(saved.extras.at("circuit:server"));
            dir.checkpoint_columns(std::move(saved)).value();
        };
        const auto prefix = protocol::Writer().varint(300).varint(static_cast<std::int32_t>(GeneratorRevision::latest)).take();
        {
            World w(c, World::Open::play);
            require(visit(w, 0) == grown(GeneratorRevision::official, 0), "a new world of a pack follows the official output");
            w.save(1100);
        }
        rewrite([&](std::vector<std::byte>& record) {
            require(record.size() > prefix.size() && std::ranges::equal(prefix, std::span(record).first(prefix.size())),
                    "the revision is saved before the generator");
            record[prefix.size() - 1] = std::byte{static_cast<unsigned char>(GeneratorRevision::latest) + 1};
        });
        require(refuses_start([&] { World w(c, World::Open::play); }), "a later revision is refused");
        rewrite([&](std::vector<std::byte>& record) { record[prefix.size() - 1] = std::byte{0}; });
        require(refuses_start([&] { World w(c, World::Open::play); }), "the original revision has no record");
        rewrite([&](std::vector<std::byte>& record) {
            record.erase(record.begin(), record.begin() + static_cast<std::ptrdiff_t>(prefix.size()));
        });
        {
            World w(c, World::Open::play);
            require(visit(w, 2) == grown(GeneratorRevision::original, 2), "a world without a revision keeps its generator");
            w.save(1101);
        }
        rewrite([&](std::vector<std::byte>& record) {
            require(!std::ranges::equal(prefix, std::span(record).first(prefix.size())), "saving does not upgrade the world");
        });
    }
}

// A later correction of the built-in presets gets a revision of its own. The
// columns that a save leaves out and the commands after it run on the saved one.
void natural_revision(bool recent) {
    using server::GeneratorRevision;
    const auto* reports = official_reports(recent ? "CIRCUIT_BIOME_REPORTS_1_21_8" : "CIRCUIT_BIOME_REPORTS_1_21_4");
    const auto* jar = official_jar(recent ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!reports || !jar) return;
    constexpr auto later = static_cast<GeneratorRevision>(static_cast<std::int32_t>(GeneratorRevision::latest) + 1);
    Temp temp;
    auto c = app::parse_config(std::string("entity-namespace=") + ns +
        "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\nomit-pristine-columns=true\n");
    c.version = recent ? "java-1.21.8" : "java-1.21.4";
    c.packs = {jar, {}, reports};
    c.world = temp.path / "live";
    c.density_preset = "minecraft:normal";
    auto next = c;
    next.newest_generator = later;
    WorldDump expected;
    {
        World w(c, World::Open::play);
        require(w.generator_revision() == GeneratorRevision::latest, "a new world takes the newest revision");
        w.commands().admit(ticket(1000, {3, 0}, 0)).value();
        w.advance();
        const auto cut = w.engine().time();
        w.request_save(1001, {true, true, true});
        // Generate after capture, before waiting for the publisher. Only the journal knows it.
        w.commands().admit(ticket(1001, {5, 0}, 0)).value();
        w.advance();
        expected = w.engine().dump();
        w.finish_check();
        require(w.checked() && w.checked()->trusted && w.checked()->tick == cut, "the captured revision opens at the cut");
    }
    {
        World w(next, World::Open::play);
        require(w.generator_revision() == GeneratorRevision::latest, "a later program keeps the revision of the world");
        require(w.engine().dump() == expected, "omitted columns and replayed commands give the same blocks");
        w.save(1002);
    }
    {
        World w(c, World::Open::play);
        require(w.generator_revision() == GeneratorRevision::latest && w.engine().dump() == expected,
                "saving in the later program does not raise the revision");
    }
    next.world = temp.path / "new";
    {
        World w(next, World::Open::play);
        require(w.generator_revision() == later, "a new world of the later program");
        w.save(1000);
    }
    auto old = next;
    old.newest_generator = GeneratorRevision::latest;
    require(refuses_start([&] { World w(old, World::Open::play); }), "the earlier program does not know its generator");
}
CIRCUIT_TEST("a natural world of 1.21.4 keeps its generator revision in a program with a later one") {
    natural_revision(false);
}
CIRCUIT_TEST("a natural world of 1.21.8 keeps its generator revision in a program with a later one") {
    natural_revision(true);
}

CIRCUIT_TEST("spatial surface materials survive compact recovery and one edited region seam") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.strata();
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=-1840961412\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "world";
        c.version = game;
        WorldDump saved;
        constexpr BlockPos west{4080, 109, 4}, east{4110, 101, 12};
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1001, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, east) == blocks::obsidian() && w.engine().block(level, west) == blocks::obsidian(),
                    "observed materials on both sides of a region boundary");
            w.save(1100);
            require(terrain_files(c) == 0, "all surface materials are reproducible");
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            w.save(1100);
            require(terrain_files(c) == 1, "one changed material");
            saved = w.engine().dump();
        }
        c.density_preset.clear();
        World w(c, World::Open::existing);
        require(w.engine().dump() == saved && w.engine().block(level, west) == blocks::glass() &&
                w.engine().block(level, east) == blocks::obsidian(), "recover one edited and one regenerated surface");
    }
}

CIRCUIT_TEST("spatial biome worlds retain the original field across edits, compact saves, Anvil and new exploration") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                     R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]})");
        constexpr auto other = "data/minecraft/worldgen/biome/desert.json";
        pack.files[other] = pack.files[pack.plains];
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=41\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.world = tmp.path / "native";
        c.version = game;
        constexpr BlockPos west{-1, 47, 0}, east{0, 47, 0}, remote{4096, 47, -1};
        const auto west_chunk = chunk_of(west), east_chunk = chunk_of(east);
        {
            World w(c, World::Open::play);
            require(w.biomes() && w.biomes()->column(west_chunk).front() == 1 &&
                    w.biomes()->column(east_chunk).back() == 0, "different sides of the origin");
            w.commands().admit(AddTicket{1000, east_chunk, 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1001, west_chunk, 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1100);
            require(terrain_files(c) == 0, "different biome columns still share unedited terrain");
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            w.save(1101);
            require(terrain_files(c) == 1, "only the edited column needs a payload");
        }
        auto implicit = c;
        implicit.density_preset.clear();
        implicit.seed = 55;
        const auto output = tmp.path / "java";
        {
            World w(implicit, World::Open::existing);
            require(w.seed() == 41 && w.biomes() && w.biomes()->palette()[1] == "minecraft:desert" &&
                    w.engine().block(level, west) == blocks::glass() && w.engine().block(level, east) == blocks::stone(),
                    "reopen without the original launch options");
            require(w.export_to(output).chunks == 2, "export both sides");
        }
        storage::PosixFilesystem fs;
        const auto manifest = fs.read_file(c.world / "manifest").value();
        pack.files[other].push_back(' ');
        pack.save();
        require(refuses_start([&] { World w(implicit, World::Open::play); }) &&
                fs.read_file(c.world / "manifest").value() == manifest, "refuse a changed biome definition");
        pack.files[other].pop_back();
        pack.save();
        c.world = tmp.path / "returned";
        c.seed = 319;
        const auto data = app::load_world_data(c);
        require(app::import_from(c, *data, output, false).chunks == 2 && terrain_files(c) == 1,
                "Anvil import retains the same sparse representation");
        implicit.world = c.world;
        {
            World w(implicit, World::Open::play);
            w.commands().admit(AddTicket{1102, chunk_of(remote), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1103, west_chunk, 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.seed() == 41 && w.biomes()->column(chunk_of(remote)).front() == 1 &&
                    w.engine().block(level, remote) == blocks::stone() && w.engine().block(level, west) == blocks::glass(),
                    "the restored profile reaches an unexplored region");
            w.save(1104);
        }
        implicit.omit_pristine_columns = false;
        {
            World w(implicit, World::Open::existing);
            require(w.biomes() && w.biomes()->column(west_chunk).back() == 1 &&
                    w.engine().block(level, remote) == blocks::stone(), "read a shared generation with omission off");
        }
    }
}

CIRCUIT_TEST("Anvil density worlds keep their generator after edits and generate an adjacent region after reimport") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.strata();
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=-1840961412\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        c.world = tmp.path / "native";
        const auto output = tmp.path / "java";
        constexpr BlockPos west{4080, 109, 4}, east{4110, 101, 12};
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            w.save(1100);
        }
        {
            World w(c, World::Open::existing);
            const auto exported = w.export_to(output);
            require(exported.chunks == 1, "export just the edited western chunk");
        }
        c.world = tmp.path / "back";
        c.seed = 83;
        const auto data = app::load_world_data(c);
        const auto imported = app::import_from(c, *data, output, false);
        require(imported.chunks == 1 && imported.seed == static_cast<std::uint64_t>(-1840961412) &&
                imported.flat_layers.empty(), "Anvil stores the original noise generator and seed");
        auto implicit = c;
        implicit.density_preset.clear();
        {
            World w(implicit, World::Open::play);
            w.commands().admit(AddTicket{1101, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1102, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, west) == blocks::glass() && w.engine().block(level, east) == blocks::obsidian(),
                    "import preserves edits and first load uses the restored profile");
            w.save(1103);
        }
        {
            World w(implicit, World::Open::existing);
            require(w.spawn() == Vec3{.5, 149., .5} && w.seed() == -1840961412 &&
                    w.engine().block(level, east) == blocks::obsidian(), "compact recovery preserves eastern materials");
        }
        c.world = tmp.path / "failed";
        const auto folder = output / "datapacks" / pack.root.filename();
        std::ofstream(folder / pack.shape, std::ios::app) << ' ';
        require(refuses_start([&] { (void)app::import_from(c, *data, output, true); }) &&
                !std::filesystem::exists(c.world / "manifest"), "a modified pack blocks import before publication");
    }
}

CIRCUIT_TEST("omitting pristine columns requires explicit selection and changes no generation settings") {
    require(!app::Config{}.omit_pristine_columns, "retain the previous format by default");
    const auto c = app::parse_config("omit-pristine-columns=true\nfloor-y=-19\n");
    require(c.omit_pristine_columns && c.floor_y == -19, "opt in alongside a floor setting");
    require(!app::parse_config("omit-pristine-columns=false\n").omit_pristine_columns, "explicit opt out");
    for (const char* value : {"", "yes", "1", "tru"})
        require(refuses_start([&] { (void)app::parse_config(std::string("omit-pristine-columns=") + value + "\n"); }),
                "malformed compact save option");
}

CIRCUIT_TEST("flat autosaves omit reproducible terrain but retain a removed block and subsequent WAL across fallback") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        auto c = app::parse_config("omit-pristine-columns=true\nfloor-y=-61\nseed=41\nautosave-ticks=20\n"
                                   "log-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = game;
        c.world = tmp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr BlockPos removed{511, -61, -1}, across{512, -61, -1};
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            settled(w);
            w.commands().admit(ticket(1030, {31, -1}, 0)).value();
            for (int tick = 1; tick <= 40; ++tick) {
                // Each change after the early snapshot must reach the final save.
                if (tick == 31) w.commands().admit(place(removed, blocks::air())).value();
                w.advance();
                w.save_if_due(1100, true);
                if (tick == 20) {
                    settled(w);
                    require(w.engine().block(level, removed) == blocks::stone() &&
                            w.engine().block(level, across) == blocks::stone(), "floor spans the region boundary");
                    require(terrain_files(c) == 0, "early writer and publication both skipped pristine files");
                }
            }
            settled(w);
            require(terrain_files(c) == 1 && w.engine().block(level, removed) == blocks::air(),
                    "only the edited column needs its own file, found " + std::to_string(terrain_files(c)));
            w.commands().admit(ticket(1110, {-32, 1}, 0)).value();
            w.advance();
            expected = w.engine().dump();
        }
        c.omit_pristine_columns = false;
        for (int trial = 0; trial < 2; ++trial) {
            if (trial) damage_latest_generation(c.world);
            World w(c, data, World::Open::existing);
            require(w.engine().dump() == expected, "complete latest and fallback histories despite disabling the writer");
            require(w.engine().block(level, removed) == blocks::air() && w.engine().block(level, across) == blocks::stone() &&
                    w.engine().block(level, {-512, -61, 16}) == blocks::stone(), "preserve the hole and expand the journal");
        }
    }
}

CIRCUIT_TEST("flat column sharing follows a restored generator and can be turned off on the next save") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool empty : {false, true}) {
        Temp tmp;
        auto c = app::parse_config("omit-pristine-columns=true\ngame-rule.spawnChunkRadius=0\n");
        c.world = tmp.path;
        c.version = game;
        c.flat_type = true;
        if (empty) {
            c.flat_biome = "minecraft:the_void";
            c.void_preset = gameplay::VoidPreset{true};
        } else {
            c.flat_layers = {{"minecraft:bedrock", 1}, {"minecraft:air", 2}, {"minecraft:stone", 1}};
            c.flat_biome = "minecraft:desert";
        }
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(ticket(1030, {0, 0}, 0)).value();
            w.advance();
            w.save(1090);
            expected = w.engine().dump();
            require(terrain_files(c) == 0 && !expected.overworld().chunks.empty(), "compact first generation");
        }
        app::Config bare;
        bare.world = c.world;
        bare.version = game;
        bare.rules = c.rules;
        bare.omit_pristine_columns = true;
        {
            World w(bare, data, World::Open::play);
            require(w.flat_biome() == c.flat_biome && w.void_preset() == empty, "preset comes from the world");
            w.commands().admit(ticket(1100, {8, 0}, 0)).value();
            w.advance();
            require(w.engine().block(level, {128, -61, 0}) == (empty ? blocks::air() : blocks::stone()),
                    "new terrain uses the saved generator");
            w.save(1110, World::SavePoint::shutdown);
            expected = w.engine().dump();
            require(terrain_files(c) == 0, "old and new columns use the same template");
        }
        bare.omit_pristine_columns = false;
        {
            World w(bare, data, World::Open::existing);
            require(w.engine().dump() == expected, "generation is independent of the writer setting");
        }
        {
            World w(bare, data, World::Open::play);
            w.save(1200, World::SavePoint::shutdown);
            expected = w.engine().dump();
            require(terrain_files(c) == expected.overworld().chunks.size(), "publish every original column when disabled");
        }
        World w(c, data, World::Open::existing);
        require(w.engine().dump() == expected, "full generation also reopens with sharing enabled");
    }
}

CIRCUIT_TEST("spatial world spawn can stand on either of the last two build layers") {
    using namespace server::anvil;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const int feet : {319, 320}) {
            DensityPack pack;
            pack.files[pack.shape] = feet == 320 ? "1" :
                R"({"type":"minecraft:y_clamped_gradient","from_y":318,"to_y":319,"from_value":1,"to_value":-1})";
            pack.replace(pack.settings, R"("spawn_target":[])", R"("spawn_target":[{"temperature":0,"humidity":0,
                "continentalness":0,"erosion":0,"depth":0,"weirdness":0,"offset":0}])");
            pack.save();
            Temp tmp;
            auto c = app::parse_config(std::string("entity-namespace=") + ns +
                "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=41\ngame-rule.spawnChunkRadius=0\n"
                "game-rule.spawnRadius=0\nomit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
            c.version = game;
            c.world = tmp.path / "fresh";
            const auto data = app::load_world_data(c);
            const auto& bundle = c.bundle();
            const auto preset = WorldgenSource::select(bundle, c.packs, *data->packs, c.density_preset).value();
            require(preset.spatial(), "a target selects the spatial path even for uniform columns");
            const auto exported = tmp.path / "anvil";
            const Vec3 spawn{.5, double(feet), .5};
            {
                World w(c, *data, World::Open::play);
                require(w.spawn() == spawn && !w.biomes(), "fixed plains keeps the original grid encoding");
                w.commands().admit(AddTicket{1000, {}, 0, TicketType::unknown, 33}).value();
                w.advance();
                require(w.engine().block(level, {0, feet - 1, 0}) == blocks::stone(), "support is a real block");
                w.save(1001);
                require(terrain_files(c) == 0, "choosing the highest surface made no edits");
            }
            {
                World opened(c, *data, World::Open::existing);
                require(opened.spawn() == spawn && opened.export_to(exported).chunks == 1, "compact recovery and export");
            }
            c.world = tmp.path / "return";
            const auto imported = app::import_from(c, *data, exported, false);
            require(imported.spawn == BlockPos{0, feet - 1, 0}, "Anvil feet convert once to support coordinates");
            constexpr PlayerKey player{51, 81};
            {
                World w(c, *data, World::Open::play);
                require(w.spawn() == spawn, "imported feet");
                w.commands().admit(AddTicket{1200, {}, 0, TicketType::unknown, 33}).value();
                w.advance();
                w.commands().admit(PlayerPresence{player, w.spawn()}).value();
                w.advance();
                require(w.engine().player(player)->avatar->position == spawn, "first presence above the top surface");
                w.commands().admit(PlayerHurt{player, 1000, static_cast<std::uint8_t>(Harm::kill)}).value();
                w.advance();
                require(w.engine().player(player)->avatar->living.dead, "lethal input");
                w.commands().admit(PlayerRespawn{player, w.spawn()}).value();
                w.advance();
                const auto body = w.engine().player(player)->avatar.value();
                require(!body.living.dead && body.position == spawn, "respawn at the same feet coordinate");
            }
            World resumed(c, *data, World::Open::existing);
            require(resumed.spawn() == spawn && resumed.engine().player(player)->avatar->position == spawn,
                    "journal recovery retains world and actual player position");
        }
    }
}

CIRCUIT_TEST("an imported world spawn survives independent density regeneration, journal replay and End return") {
    using namespace server::anvil;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DensityPack pack;
        pack.dimensions();
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlevel-type=lab:hollow\nlevel-seed=7654321\ngame-rule.spawnChunkRadius=0\n"
            "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        const auto data = app::load_world_data(c);
        const auto& bundle = c.bundle();
        const auto preset = WorldgenSource::select(bundle, c.packs, *data->packs, c.density_preset).value();
        Temp origin;
        c.world = origin.path / "initial";
        WorldDump state;
        constexpr BlockPos spawn{-40, 71, 65};
        {
            World w(c, *data, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(spawn), 0, TicketType::unknown, 33}).value();
            w.advance();
            state = w.engine().dump();
        }
        ExportOptions out;
        out.seed = 7654321;
        out.spawn = spawn;
        out.expected_entity_namespace = c.entity_namespace;
        out.write_dimensions = true;
        for (const auto heading : {0.f, -0.f, -91.125f}) {
            Temp tmp;
            const auto exact = [&](float angle) {
                return std::bit_cast<std::uint32_t>(heading) == std::bit_cast<std::uint32_t>(angle);
            };
            const auto source = tmp.path / "source";
            out.spawn_angle = heading;
            require(export_pack_world(state, bundle, source, preset, out).has_value(), "write a relocated spawn");
            c.world = tmp.path / "native";
            const auto imported = app::import_from(c, *data, source, false);
            require(imported.spawn == spawn && exact(imported.spawn_angle), "keep the precise source fields");
            auto implicit = c;
            implicit.density_preset.clear();
            implicit.seed = 83;
            WorldDump expected;
            {
                World w(implicit, *data, World::Open::play);
                require(w.spawn() == Vec3{-39.5, 72., 65.5} && exact(w.spawn_angle()), "first open at the saved feet");
                w.commands().admit(AddTicket{1200, {-4, 4}, 0, TicketType::unknown, 33}).value();
                w.advance();
                w.save(1201);
                w.commands().admit(AddTicket{1201, {-5, 4}, 0, TicketType::unknown, 33}).value();
                w.advance();
                expected = w.engine().dump();
            }
            {
                World w(implicit, *data, World::Open::existing);
                require(w.engine().dump() == expected && w.seed() == 7654321 &&
                        w.spawn() == Vec3{-39.5, 72., 65.5} && exact(w.spawn_angle()), "recover through compact terrain");
                const auto back = tmp.path / "back";
                w.export_to(back);
                ImportOptions options;
                options.read_dimensions = true;
                options.entity_namespace = c.entity_namespace;
                const auto again = import_pack_world(back, bundle, preset, options).value();
                require(again.report.spawn == spawn && exact(again.report.spawn_angle), "preserve the fields on export");
            }
            if (heading == 0.f) continue;
            constexpr auto end = DimensionId::the_end;
            {
                World w(implicit, *data, World::Open::play);
                w.commands().admit(ticket(1301, {}, 1), end).value();
                w.commands().admit(ticket(1302, chunk_of(spawn), 1)).value();
                w.advance();
                w.commands().admit(place({0, 64, 0}, registry_block("end_portal")), end).value();
                w.commands().admit(SpawnItem{{.5, 64.5, .5}, {}, {items::coal, 2}, 17, 84, true, true}, end).value();
                w.advance();
                const auto pending = w.engine().dump();
                require(pending.level(end).entities.size() == 1, "the portal has a traveller");
                const auto yaw = pending.level(end).entities.front().item().rotation.yaw;
                w.advance();
                expected = w.engine().dump();
                const auto& returned = expected.overworld().entities;
                require(returned.size() == 1 && returned.front().position.x == -39.5 && returned.front().position.z == 65.5 &&
                        returned.front().item().rotation.yaw == yaw + (bundle.protocol == 772 ? heading : 0.f),
                        "use the imported horizontal position and release-specific heading");
            }
            World replay(implicit, *data, World::Open::existing);
            require(replay.engine().dump() == expected && exact(replay.spawn_angle()), "the same return replays after restart");
        }
        const auto failed = origin.path / "failed";
        const auto rejects = [&](BlockPos pos, float heading) {
            out.spawn = pos;
            out.spawn_angle = heading;
            return !export_pack_world(state, bundle, failed, preset, out) && !std::filesystem::exists(failed);
        };
        require(rejects({-world_border - 1, 0, 0}, 0.f) && rejects({0, 0, world_border}, 0.f) &&
                rejects({0, INT32_MAX, 0}, -0.f) && rejects({0, bundle.world.min_y - 1, 0}, 0.f) &&
                rejects({0, bundle.world.min_y + bundle.world.height, 0}, 0.f) &&
                rejects(spawn, std::numeric_limits<float>::infinity()) &&
                rejects(spawn, std::numeric_limits<float>::quiet_NaN()), "reject invalid coordinates and non-finite headings");
    }
}

CIRCUIT_TEST("independent spawn metadata rejects redundant, mismatched, out-of-bounds or non-finite records") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DensityPack pack;
        pack.save();
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlevel-type=lab:hollow\ngame-rule.spawnChunkRadius=0\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        storage::PosixFilesystem fs;
        for (int variant = 0; variant < 8; ++variant) {
            Temp tmp;
            c.world = tmp.path;
            c.use_v15 = variant != 7;
            const auto& bundle = c.bundle();
            { World initial(c, World::Open::play); }
            {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id), c.entity_namespace);
                auto saved = dir.recover().value().value().checkpoint;
                auto& bytes = saved.extras.at("circuit:server");
                protocol::Writer profile;
                profile.varint(14).string("lab:hollow", 256);
                const auto before = profile.take();
                const auto offset = before.size();
                require(bytes.size() >= offset + 17 && std::ranges::equal(before, std::span(bytes).first(offset)) &&
                        bytes[offset] == std::byte{5}, "the default spawn retains the v14 representation");
                protocol::Writer prefix;
                prefix.varint(23);
                if (variant == 0) prefix.f32(0.f);
                else if (variant == 1) prefix.f32(std::numeric_limits<float>::infinity());
                else if (variant == 2) prefix.f32(std::numeric_limits<float>::quiet_NaN());
                else prefix.f32(-0.f);
                if (variant == 3) bytes[offset + 5] = std::byte{0x7f};
                if (variant == 4) bytes[offset + 9] = std::byte{0x7f};
                if (variant == 5) prefix.varint(23).f32(90.f);
                if (variant == 6) bytes.resize(0);
                const auto header = prefix.take();
                bytes.insert(bytes.begin(), header.begin(), header.end());
                dir.checkpoint_columns(std::move(saved)).value();
            }
            const auto manifest = fs.read_file(c.world / "manifest").value();
            require(refuses_start([&] { World invalid(c, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == manifest, "reject before publishing any changes");
        }
    }
}

CIRCUIT_TEST("world spawn angle survives import, play, shutdown and a second Anvil conversion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        c.rules["spawnChunkRadius"] = 0;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        for (const auto angle : {0.f, -0.f, 45.f, -91.125f}) {
            Temp temp;
            c.world = temp.path / "world";
            const auto exact = [&](float got) {
                return std::bit_cast<std::uint32_t>(got) == std::bit_cast<std::uint32_t>(angle);
            };
            const auto source = temp.path / "original";
            server::anvil::ExportOptions options;
            options.spawn = {9, -61, 8};
            options.spawn_angle = angle;
            options.flat_layers = {{"minecraft:air", 3}, {"minecraft:stone", 1}};
            options.flat_biome = "minecraft:desert";
            export_marked_columns(c, source, options);
            require(exact(app::import_from(c, data, source, false).spawn_angle), "correct import report");
            {
                World w(c, data, World::Open::play);
                require(exact(w.spawn_angle()) && w.spawn() == contracts::Vec3{9.5, -60., 8.5}, "correct spawn on first open");
                w.advance();
                w.save(1001, World::SavePoint::shutdown);
            }
            {
                storage::PosixFilesystem fs;
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id));
                const auto saved = dir.recover().value().value().checkpoint;
                const auto& metadata = saved.extras.at("circuit:server");
                require(exact(0.f) ? metadata.front() == std::byte{6}
                                   : metadata.front() == std::byte{13} && metadata.at(5) == std::byte{6},
                        "only a present angle wraps the historical biome record");
            }
            World w(c, data, World::Open::existing);
            const auto target = temp.path / "round_trip";
            w.export_to(target);
            const auto back = server::anvil::import_world(target, c.bundle(), {.read_flat_biome = true}).value();
            require(exact(w.spawn_angle()) && exact(back.report.spawn_angle) && back.report.spawn == options.spawn &&
                    back.report.flat_biome == options.flat_biome && back.report.flat_layers == options.flat_layers,
                    "reopening and converting preserve terrain and spawn together");
        }
    }
}

CIRCUIT_TEST("world spawn angle metadata fails closed on noncanonical or incomplete inputs") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = game;
        c.rules["spawnChunkRadius"] = 0;
        const auto& bundle = c.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        for (int variant = 0; variant != 8; ++variant) {
            Temp temp;
            c.world = temp.path;
            { World initial(c, data, World::Open::play); }
            storage::PosixFilesystem fs;
            {
                storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id));
                auto saved = dir.recover().value().value().checkpoint;
                auto& bytes = saved.extras.at("circuit:server");
                protocol::Writer prefix;
                prefix.varint(13);
                if (variant == 0) prefix.u8(0);
                else if (variant == 1) prefix.f32(0.f);
                else if (variant == 2) prefix.f32(std::numeric_limits<float>::infinity());
                else if (variant == 3) prefix.f32(std::numeric_limits<float>::quiet_NaN());
                else prefix.f32(30.f);
                if (variant == 4) bytes[0] = std::byte{3};
                if (variant == 5) bytes[0] = std::byte{13};
                if (variant == 6) bytes[0] = std::byte{8};
                if (variant == 7 || variant == 0) bytes.clear();
                const auto header = prefix.take();
                bytes.insert(bytes.begin(), header.begin(), header.end());
                dir.checkpoint_columns(std::move(saved)).value();
            }
            const auto manifest = fs.read_file(c.world / "manifest").value();
            require(refuses_start([&] { World invalid(c, data, World::Open::play); }) &&
                    fs.read_file(c.world / "manifest").value() == manifest, "reject before a write or upgrade");
        }
    }
}


CIRCUIT_TEST("a global sea regenerates clean columns and preserves submerged edits across Anvil") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":35)");
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=41\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        c.world = tmp.path / "sea";
        constexpr BlockPos west{-1, -16, 0}, east{0, -16, 0}, far{4096, -16, -1};
        const auto check = [&](World& w) {
            require(w.seed() == 41 && w.engine().block(level, west) == blocks::glass() &&
                    w.engine().block(level, east) == blocks::water_source(), "only one side of the seam changed");
        };
        const auto pending_water = [](const WorldDump& dump) {
            std::vector<std::pair<BlockPos, Tick>> keys;
            for (const auto& event : dump.overworld().ticks) {
                require(event.list == TickList::fluid && event.tick.block == BlockType::water,
                        "a source update keeps its fluid key");
                keys.emplace_back(event.tick.pos, event.tick.due);
            }
            std::ranges::sort(keys);
            return keys;
        };
        std::vector<std::pair<BlockPos, Tick>> pending;
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1001, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1002);
            require(w.engine().block(level, west) == blocks::water_source() &&
                    w.engine().block(level, east) == blocks::water_source() && terrain_files(c) == 0,
                    "both untouched columns share the source");
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            check(w);
            pending = pending_water(w.engine().dump());
            require(pending.size() == 5, "all five loaded neighbouring sources must be revisited");
            w.save(1003);
            require(terrain_files(c) >= 1, "the changed column needs its own payload");
        }
        const auto output = tmp.path / "exports";
        auto launch = c;
        launch.seed = 777;
        launch.density_preset.clear();
        {
            World w(launch, World::Open::existing);
            check(w);
            require(pending_water(w.engine().dump()) == pending, "native recovery retains source positions and deadlines");
            const auto report = w.export_to(output);
            require(report.chunks == 2 && report.scheduled_ticks == pending.size(), "export neighbouring liquid and edited columns");
        }
        c.world = tmp.path / "import";
        c.seed = 0;
        const auto data = app::load_world_data(c);
        const auto report = app::import_from(c, *data, output, false);
        require(report.chunks == 2 && report.scheduled_ticks == pending.size(), "import both columns and pending updates");
        launch.world = c.world;
        {
            World w(launch, World::Open::play);
            // Anvil imports are cold until a ticket loads the column.
            const auto cold = w.engine().dump();
            require(pending_water(cold) == pending, "Anvil retains each scheduled source and deadline");
            require(state_at(cold, west) == blocks::glass() && state_at(cold, east) == blocks::water_source(),
                    "the cold checkpoint already owns the edit and neighbouring source");
            w.commands().admit(AddTicket{1004, chunk_of(far), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1005, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1006, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            check(w);
            require(w.engine().block(level, far) == blocks::water_source(), "an unexplored section uses the saved sea");
            w.save(1007);
        }
    }
}

CIRCUIT_TEST("spatial spline terrain preserves an edited seam when later columns use the saved graph") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp tmp;
        DensityPack pack;
        pack.terrace();
        pack.save();
        auto c = app::parse_config("level-type=lab:hollow\nlevel-seed=-1840961412\ngame-rule.spawnChunkRadius=0\n"
                                   "omit-pristine-columns=true\nlog-sync-ticks=1\ndata-pack=" + pack.root.string() + "\n");
        c.version = game;
        c.world = tmp.path / "spline";
        constexpr BlockPos west{4080, 150, 0}, east{4096, 148, 0};
        const auto count = [](const WorldDump& snapshot, ChunkPos column) {
            return std::ranges::count_if(snapshot.level(level).blocks, [&](const auto& entry) {
                return chunk_of(entry.first) == column;
            });
        };
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{.5, 135., .5}, "highest non-air cell of the curve at spawn");
            w.commands().admit(AddTicket{1100, chunk_of(west), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(count(w.engine().dump(), chunk_of(west)) == 54315, "western reference column");
            w.commands().admit(place(west, blocks::glass())).value();
            w.advance();
            w.save(1101);
        }
        c.seed = 55;
        c.density_preset.clear();
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1101, chunk_of(east), 0, TicketType::unknown, 33}).value();
            w.advance();
            const auto snapshot = w.engine().dump();
            require(count(snapshot, chunk_of(east)) == 52796 && !state_at(snapshot, east).is_air() &&
                    state_at(snapshot, {4096, 149, 0}).is_air(), "adjacent reference column after restart");
            require(state_at(snapshot, west) == blocks::glass(), "regeneration preserves earlier changes");
            w.save(1102);
            w.finish_check();
            require(terrain_files(c) == 2, "the fallback holds the loaded version while the current column sleeps");
            w.advance();
            w.save(1102);
            w.finish_check();
            require(terrain_files(c) == 1, "only the modified column needs a file after checkpoint rotation");
        }
    }
}

CIRCUIT_TEST("Anvil player files stay offline until login and export the replayed body and inventory") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = game;
        c.world = temp.path / "native";
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        state.entity_namespace = c.entity_namespace;
        state.next_entity_id = 1;
        auto& surface = state.level(level);
        surface.chunks.push_back({.pos = {0, 0}});
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z)
                surface.blocks.emplace_back(BlockPos{x, -61, z}, blocks::stone().raw());
        constexpr PlayerKey id{0x82348201, 0xf81c90123};
        auto& owner = state.players.emplace_back();
        owner.player = id;
        owner.avatar.emplace().position = {.5, -60, .5};
        owner.avatar->on_ground = true;
        owner.avatar->game_mode = 0;
        owner.profile.set_arrival({{0., -.0784000015258789, 0.}, 173, 4, 0});
        owner.profile.score = 15;
        owner.xp_total = 15;
        owner.xp_level = 2;
        owner.xp_seed = 345;
        owner.slots[36] = {items::stone, 3};
        owner.ender[17] = {items::stone, 5};
        KnowledgeData knowledge;
        knowledge.recipes["minecraft:oak_planks"] = true;
        owner.knowledge = Knowledge::make(knowledge).value();
        server::anvil::ExportOptions out;
        out.write_dimensions = true;
        out.expected_entity_namespace = c.entity_namespace;
        out.players.emplace();
        out.forced_chunks = {{0, 0}};
        const auto source = temp.path / "source";
        require(server::anvil::export_world(state, c.bundle(), source, out).value().players == 1, "one source file");
        require(app::import_from(c, data, source, false).players == 1, "first conversion reports one UUID");
        {
            World live(c, data, World::Open::play);
            const auto start = live.engine().dump();
            require(start.players == state.players && start.overworld().presences.empty(), "avatar only before login");
            live.advance();
            live.commands().admit(PlayerResume{id, 0}).value();
            live.commands().admit(ChangeExperience{id, -35}).value();
            live.commands().admit(SetPlayerSlot{id, 36, {items::stone, 7}}).value();
            live.advance();
            const auto updated = live.engine().dump();
            require(updated.overworld().presences.size() == 1 && updated.players.front().profile.score == -20 &&
                    updated.players.front().xp_total == 0 && !updated.players.front().profile.arrival(),
                    "first login discards entry motion and score is independent of XP clamping");
            live.commands().admit(PlayerPresence{id, {}, false, false}).value();
            live.advance();
            // Recover the live change log, with no intervening explicit checkpoint.
        }
        const auto copy = temp.path / "survival";
        {
            World loaded(c, data, World::Open::existing);
            const auto snapshot = loaded.engine().dump();
            require(snapshot.players.size() == 1 && snapshot.overworld().presences.empty() &&
                    snapshot.players.front().slots[36].count == 7 && snapshot.players.front().profile.score == -20,
                    "durable WAL restored an offline avatar");
            require(loaded.export_to(copy).players == 1, "server conversion exports the current avatar");
            require(loaded.export_to(temp.path / "solo", id).players == 1, "export an explicit local player");
        }
        c.world = temp.path / "local";
        require(app::import_from(c, data, temp.path / "solo", false, false, false, id).players == 1, "read Data.Player");
        {
            World local(c, data, World::Open::existing);
            require(local.engine().player(id)->slots[36].count == 7, "the explicitly mapped local player resumes");
        }
        c.world = temp.path / "reopened";
        require(app::import_from(c, data, copy, false).players == 1, "import the exported player data");
        World again(c, data, World::Open::existing);
        const auto restored = again.engine().dump();
        const auto& player = restored.players.at(0);
        require(player.player == id && player.profile.score == -20 && player.xp_total == 0 && player.xp_seed == 345 &&
                player.slots[36].count == 7 && player.ender == owner.ender && player.knowledge == owner.knowledge,
                "the original inventory and old damage timers do not override the played state");
    }
}

CIRCUIT_TEST("Structure settings survive conversion and cold export in the server header") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = c.entity_namespace;
        auto& surface = state.level(level);
        surface.chunks.push_back({.pos = {0, 0}});
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) surface.blocks.emplace_back(BlockPos{x, -61, z}, blocks::stone().raw());
        server::anvil::ExportOptions out;
        out.expected_entity_namespace = c.entity_namespace;
        out.write_dimensions = true;
        out.bonus_chest = true;
        out.structures = {true, false, {"minecraft:swamp_huts"}, true};
        const auto source = temp.path / "source";
        server::anvil::export_world(state, c.bundle(), source, out).value();
        c.world = temp.path / "compact";
        c.omit_pristine_columns = true;
        require(app::import_from(c, data, source, false).structures == out.structures, "recognize the structure source");
        const auto target = temp.path / "cold";
        {
            World w(c, data, World::Open::existing);
            require(w.export_to(target).chunks == 1, "conversion retains the imported column");
        }
        c.world = temp.path / "again";
        const auto result = app::import_from(c, data, target, false);
        require(result.structures == out.structures && result.bonus_chest, "prefix 26 wraps prefix 24");
    }
}

CIRCUIT_TEST("Anvil conversion omits reproducible flat columns immediately and keeps dimension-local payloads") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = game;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = c.entity_namespace;
        const auto layer = blocks::stone().raw();
        const auto forest = gameplay::ColumnBiomes::create(level, {"minecraft:forest"}, {}).value();
        auto& surface = state.level(level);
        for (int x = -1; x <= 1; ++x) {
            surface.chunks.push_back({.pos = {x, 0}});
            if (x == 1) surface.chunks.back().biomes = forest;
            for (int i = 0; i < 16; ++i)
                for (int z = 0; z < 16; ++z) surface.blocks.emplace_back(BlockPos{16 * x + i, -61, z}, layer);
        }
        constexpr auto nether = DimensionId::the_nether;
        constexpr auto end = DimensionId::the_end;
        for (auto dim : {nether, end}) {
            auto& l = state.level(dim);
            l.chunks.push_back({.pos = {0, 0}});
            l.blocks.emplace_back(BlockPos{2, 4, 7}, dim == nether ? layer : blocks::glass().raw());
        }
        server::anvil::ExportOptions out;
        out.expected_entity_namespace = c.entity_namespace;
        out.write_dimensions = true;
        out.forced_chunks = {{0, 0}};
        out.other_forced = {{nether, {0, 0}}, {end, {0, 0}}};
        const auto source = temp.path / "source";
        const auto saved = server::anvil::export_world(state, c.bundle(), source, out);
        require(saved && saved->chunks == 5, saved ? "all source chunks" : saved.error());
        std::optional<WorldDump> reference;
        for (bool compact : {false, true}) {
            c.world = temp.path / (compact ? "compact" : "complete");
            c.omit_pristine_columns = compact;
            const auto report = app::import_from(c, data, source, false);
            require(report.chunks == 5 && report.forced_chunks == out.forced_chunks &&
                    report.other_forced == out.other_forced, "all permanent selections at conversion");
            const auto files = storage::PosixFilesystem{}.list(c.world).value();
            const auto count = std::ranges::count_if(files, [](const auto& f) { return f.starts_with("col-"); });
            require(count == (compact ? 3 : 5), "omit only exact plains columns before the first startup");
            {
                World reader(c, data, World::Open::existing);
                const auto restored = reader.engine().dump();
                require(reader.stored_biomes() && reader.next_ticket() == 1003 && restored.tickets.size() == 3 &&
                        restored.overworld().chunks.at(2).biomes == forest &&
                        restored.overworld().blocks == state.overworld().blocks, "biome-only change and negative coordinate");
                if (reference) require(restored == *reference, "the compact representation is lossless");
                else reference = restored;
                const auto copy = temp.path / (compact ? "export-compact" : "export-full");
                reader.export_to(copy);
                server::anvil::ImportOptions in;
                in.entity_namespace = c.entity_namespace;
                in.read_dimensions = true;
                const auto after = server::anvil::import_world(copy, c.bundle(), in);
                require(after && after->report.forced_chunks == out.forced_chunks &&
                        after->report.other_forced == out.other_forced &&
                        after->state.overworld().chunks.at(2).biomes == forest &&
                        after->state.level(nether).blocks == state.level(nether).blocks &&
                        after->state.level(end).blocks == state.level(end).blocks, "immediate export after recovery");
            }
            {
                World live(c, data, World::Open::play);
                live.advance();
                const auto active = live.engine().dump();
                for (auto dim : contracts::level_order) {
                    const auto& columns = active.level(dim).chunks;
                    const auto spot = std::ranges::find(columns, ChunkPos{}, &WorldDump::Chunk::pos);
                    require(spot != columns.end() && spot->level == ChunkLevel::entity_ticking,
                            "each dimension activates its own forced center");
                }
            }
        }
    }
}

CIRCUIT_TEST("empty secondary columns survive disk recovery, a local edit and disabling omission") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config(std::string("entity-namespace=") + ns +
            "\nplayer-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\nomit-pristine-columns=true\n");
        c.version = game;
        c.world = temp.path;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr auto lower = DimensionId::the_nether;
        constexpr auto end = DimensionId::the_end;
        constexpr BlockPos cell{-17, 63, 31};
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            for (auto [id, dim] : {std::pair{1001u, level}, {1002u, lower}, {1003u, end}})
                w.commands().admit(AddTicket{id, chunk_of(cell), 0, TicketType::unknown, 33}, dim).value();
            w.advance();
            require(w.engine().block(lower, cell) == blocks::air() && w.engine().block(end, cell) == blocks::air(),
                    "both empty dimensions are loaded at matching coordinates");
            w.save(1004);
            require(terrain_files(c) == 0, "the shared floor and empty columns need no files");
            w.commands().admit(place(cell, blocks::glass()), lower).value();
            w.advance();
            w.save(1004);
            require(terrain_files(c) == 1 && w.engine().block(lower, cell) == blocks::glass() &&
                    w.engine().block(end, cell) == blocks::air(), "only the edited Nether column owns a payload");
            expected = w.engine().dump();
        }
        damage_latest_generation(c.world);
        c.omit_pristine_columns = false;
        {
            World w(c, data, World::Open::play);
            require(w.engine().dump() == expected, "replay the dimension-specific edit on the compact fallback");
            std::size_t columns{};
            for (const auto& dimension : expected.levels) columns += dimension.chunks.size();
            w.save(1004);
            require(columns >= 3 && terrain_files(c) == columns, "switch back to one file per coordinate and dimension");
        }
    }
}

CIRCUIT_TEST("a moved world spawn migrates the start ticket and survives the log, checkpoint and Anvil export") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = game;
        c.world = temp.path / "world";
        c.set("entity-namespace", ns);
        c.set("player-rules", "v15");
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr SetWorldSpawn point{{-17, 58, 35}, 75};
        constexpr Vec3 feet{-16.5, 58., 35.5};
        {
            World w(c, data, World::Open::play);
            w.commands().admit(spawn_radius(1)).value();
            w.commands().admit(SetWorldSpawn{{63, 11, -11}, -90}).value();
            w.commands().admit(point).value();
            w.advance();
            check_start(w.engine().dump(), 1, {-2, 2});
            require(w.spawn() == feet && w.spawn_angle() == 75, "only the final home receives the ticket");
        }
        {
            World w(c, data, World::Open::play);
            require(w.spawn() == feet && w.spawn_angle() == 75, "the first recovery replays the override");
            w.advance();
            check_start(w.engine().dump(), 1, {-2, 2});
            w.save(1000);
        }
        const auto exported = temp.path / "region-copy";
        {
            World w(c, data, World::Open::existing);
            require(w.engine().dump().world_spawn == point && w.spawn() == feet, "checkpoint recovery");
            (void)w.export_to(exported);
        }
        c.world = temp.path / "round-trip";
        const auto report = app::import_from(c, data, exported, false);
        require(report.spawn == BlockPos{-17, 57, 35} && report.spawn_angle == 75, "Anvil Y records feet");
        World round_trip(c, data, World::Open::play);
        round_trip.advance();
        require(round_trip.spawn() == feet && round_trip.spawn_angle() == 75, "return to native storage");
        check_start(round_trip.engine().dump(), 1, {-2, 2});
    }
}

CIRCUIT_TEST("a world default mode survives recovery and the next startup reasserts configuration") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("game-mode=spectator\nfloor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = id;
        c.world = temp.path / "world";
        c.set("entity-namespace", ns);
        require(refuses_start([&] { (void)c.bundle(); }), "pre-v15 spectator start");
        c.set("player-rules", "v15");
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr PlayerKey alex{4, 2};
        WorldDump expected;
        {
            World world(c, data, World::Open::play);
            world.commands().admit(PlayerPresence{alex, {.5, 1., .5}}).value();
            world.commands().admit(PlayerMode{alex, 0}).value();
            world.advance();
            world.save(1100);
            world.commands().admit(SetDefaultGameMode{2}).value();
            world.advance();
            expected = world.engine().dump();
            require(expected.default_game_mode == 2 && world.engine().player(alex)->avatar->game_mode == 0, "live override");
        }
        {
            World replay(c, data, World::Open::existing);
            require(replay.engine().dump() == expected && replay.engine().globals().default_game_mode == 2, "journal only");
        }
        {
            World world(c, data, World::Open::play);
            // The join path can see the pending write before this first tick.
            world.advance();
            require(world.engine().globals().default_game_mode == 3 &&
                    world.engine().player(alex)->avatar->game_mode == 0, "startup changes the default only");
            world.save(1101);
            expected = world.engine().dump();
        }
        {
            World replay(c, data, World::Open::existing);
            require(replay.engine().dump() == expected, "new header after startup");
        }
        damage_latest_generation(c.world);
        World fallback(c, data, World::Open::existing);
        require(fallback.engine().dump() == expected, "fallback retains the configured override");
    }
}

CIRCUIT_TEST("cold snowballs reject a version change and malformed components before publication") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) for (const bool broken : {false, true}) {
        Temp temp;
        auto config = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        config.version = release;
        config.world = temp.path / "world";
        config.set("entity-namespace", ns);
        config.set("player-rules", "v15");
        const auto& bundle = config.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        {
            World initial(config, data, World::Open::play);
            initial.commands().admit(ticket(1000, {}, 0)).value();
            initial.advance();
            initial.save(1001);
        }
        storage::PosixFilesystem fs;
        WorldDump expected;
        {
            storage::WorldDirectory dir(fs, config.world, release, std::string(bundle.rules->id), config.entity_namespace);
            auto snapshot = dir.recover().value().value().checkpoint;
            auto& state = snapshot.state;
            auto& ball = state.level(level).entities.emplace_back(EntityKind::snowball);
            ball.assign_spawn_id({state.next_entity_id++});
            ball.uuid = {70, 81};
            ball.position = {4.5, 3, 4.5};
            ball.velocity = {0, 0, 1.5};
            ball.last_tick = state.time;
            const auto patch = ComponentPatch::make(bundle.protocol,
                {{0, broken ? std::vector{std::byte{10}} : std::vector{std::byte{10}, std::byte{0}}}}, {}, {});
            ball.snowball().thrown = SnowballThrow{{83, 10}, 0, 0, false, {items::snowball, 1, 0, patch}};
            expected = state;
            dir.checkpoint_columns(std::move(snapshot)).value();
        }
        const auto files = [&] {
            std::map<std::filesystem::path, std::string> hashes;
            for (const auto& file : std::filesystem::recursive_directory_iterator(config.world))
                if (file.is_regular_file()) hashes[file.path()] = storage::sha256_hex(fs.read_file(file.path()).value());
            return hashes;
        };
        const auto before = files();
        auto changed = config;
        changed.version = bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4";
        const auto other = server::load_server_data(changed.bundle(), {}).value();
        require(refuses_start([&] { World wrong(changed, other, World::Open::play); }) && before == files(),
                "a cross-version restart leaves each file unchanged");
        if (broken) {
            require(refuses_start([&] { World wrong(config, data, World::Open::play); }) && before == files(),
                    "a truncated component fails before the checkpoint or WAL changes");
        } else {
            World recovered(config, data, World::Open::existing);
            require(recovered.engine().dump() == expected, "a valid throw retains metadata and speed");
        }
    }
}

CIRCUIT_TEST("server recovery validates carried arrow components before accepting a world") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.version = id;
        c.world = temp.path / "world";
        c.set("entity-namespace", ns);
        c.set("player-rules", "v15");
        const auto& bundle = c.bundle();
        auto data = server::load_server_data(bundle, {}).value();
        auto game = std::make_shared<GameData>();
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        game->arrow_effects_of = [codec](const ItemStack& item) { return server::arrow_effects(*codec, item); };
        data.game = game;
        const ItemStack special{items::tipped_arrow, 1, 0, codec->with_potion({}, 1, {}).value()};
        constexpr PlayerKey archer{84, 42};
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(ticket(1000, {}, 0)).value();
            w.advance();
            w.commands().admit(PlayerPresence{archer, {8.5, 1, 8.5}}).value();
            w.commands().admit(PlayerMode{archer, 0}).value();
            w.commands().admit(SetPlayerSlot{archer, 36, {items::bow, 1}}).value();
            w.commands().admit(SetPlayerSlot{archer, 45, special}).value();
            w.commands().admit(PlayerBow{archer, 36, 20, 0, 90, 9493}).value();
            w.advance();
            w.advance();
            expected = w.engine().dump();
            const auto& arrows = expected.overworld().entities;
            require(arrows.size() == 1 && arrows.front().arrow().in_ground && arrows.front().arrow().shot &&
                    arrows.front().arrow().shot->projectile == special, "a carried potion stack was saved");
            w.save(1001);
        }
        storage::PosixFilesystem fs;
        const auto manifest = fs.read_file(c.world / "manifest").value();
        data.game.reset();
        require(refuses_start([&] { World w(c, data, World::Open::play); }), "no decoder for a carried potion");
        // An arrow keeps a stack without effects, and an intangible one that
        // a player may pick up; the rules launch both.
        for (const bool intangible : {false, true}) {
            auto other = std::make_shared<GameData>();
            other->arrow_effects_of = [intangible](const ItemStack&) {
                return intangible ? std::optional{GameData::ArrowEffects{{}, {}, true}} : std::nullopt;
            };
            data.game = other;
            const auto opened = World(c, data, World::Open::existing).engine().dump();
            require(opened == expected, "the world opens with an unusual load");
        }
        require(fs.read_file(c.world / "manifest").value() == manifest, "failed recovery did not publish a new world");
        data.game = game;
        World recovered(c, data, World::Open::existing);
        require(recovered.engine().dump() == expected, "valid carried item is still readable");
    }
}
} // namespace

CIRCUIT_TEST("a zero-layer platform retains its generator and edits across the journal, checkpoints and Anvil") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) for (const bool list : {false, true}) {
        Temp temp;
        app::Config c;
        c.version = game;
        c.world = temp.path / "world";
        c.sync = 1;
        c.rules["spawnChunkRadius"] = 0;
        c.flat_type = true;
        c.omit_pristine_columns = true;
        c.void_preset = gameplay::VoidPreset{list, true};
        c.flat_biome = "minecraft:the_void";
        const auto& bundle = c.bundle();
        const auto data = server::load_server_data(bundle, {}).value();
        constexpr auto level = DimensionId::overworld;
        constexpr BlockPos edit{8, -61, 8};
        const auto home = [&](World& w) {
            require(w.void_preset() && w.flat_biome() == c.flat_biome && w.spawn() == Vec3{0.5, -60., 0.5},
                    "start one block above the platform at the world origin");
        };
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            w.commands().admit(AddTicket{1000, {}, 0, TicketType::unknown, 33}).value();
            w.advance();
            home(w);
            const auto block = registry::find_block(bundle.schema.content_release, "minecraft:cobblestone").value();
            require(w.engine().block(level, edit) == BlockState::registered(registry::block(block).default_state),
                    "fresh center");
            w.save(1001);
            require(terrain_files(c) == 0, "an unmodified platform is reproduced by its snapshot recipe");
            w.commands().admit(place(edit, blocks::glass())).value();
            w.advance();
            w.save(1001);
            require(terrain_files(c) == 1, "the changed center has a payload");
            w.commands().admit(AddTicket{1001, {-1, -1}, 0, TicketType::unknown, 33}).value();
            w.advance();
            expected = w.engine().dump();
            require(state_at(expected, edit) == blocks::glass() && state_at(expected, {-8, -61, -8}) == blocks::stone(),
                    "an edit and a new corner before replay");
        }
        storage::PosixFilesystem fs;
        {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(bundle.rules->id));
            const auto recovered = dir.recover().value().value();
            const auto& extra = recovered.checkpoint.extras.at("circuit:server");
            require(extra.front() == std::byte{9} && extra.back() == (list ? std::byte{1} : std::byte{}) &&
                    recovered.inputs.size() == 1, "the feature and optional list precede journal generation");
        }
        auto bad = c;
        bad.void_preset = gameplay::VoidPreset{list};
        const auto before = fs.read_file(c.world / "manifest").value();
        require(refuses_start([&] { World rejected(bad, data, World::Open::play); }) &&
                fs.read_file(c.world / "manifest").value() == before, "cannot silently turn off the platform");
        app::Config bare;
        bare.version = game;
        bare.world = c.world;
        {
            World w(bare, data, World::Open::play);
            home(w);
            require(w.engine().dump() == expected, "journal creates the same platform without explicit settings");
            w.save(1002);
        }
        const auto path = temp.path / "export";
        {
            World w(bare, data, World::Open::existing);
            w.export_to(path);
        }
        bad.world = temp.path / "refused";
        require(refuses_start([&] { app::import_from(bad, data, path, false); }) &&
                !std::filesystem::exists(bad.world), "reject an import with a conflicting generator");
        bare.world = temp.path / "import";
        const auto report = app::import_from(bare, data, path, false);
        require(report.void_preset == c.void_preset && report.spawn == BlockPos{0, -61, 0} && report.flat_layers.empty(),
                "conversion preserves the generator separately from its blocks");
        World w(bare, data, World::Open::play);
        home(w);
        w.commands().admit(ticket(2000, {}, 1)).value();
        w.advance();
        require(w.engine().block(level, edit) == blocks::glass() &&
                w.engine().block(level, {24, -61, 24}) == blocks::stone() &&
                w.engine().block(level, {25, -61, 24}) == blocks::air(), "new corner without replacing the edit");
    }
}

struct FlatTreeFixture {
    Temp tmp;
    std::filesystem::path pack{tmp.path / "sample"};

    void file(const char* name, const std::string& body) {
        const auto path = pack / name;
        std::filesystem::create_directories(path.parent_path());
        auto stream = std::ofstream(path, std::ios::binary);
        stream << body;
        require(stream.good(), "write tree fixture");
    }

    void make_tree(const std::string& random, const std::string& shape = "fancy") {
        file("data/sample/worldgen/configured_feature/straight.json",
             R"({"type":"minecraft:tree","config":{
                "force_dirt":true,"ignore_vines":true,"decorators":[],
                "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
                "trunk_provider":{"type":"minecraft:simple_state_provider",
                                  "state":{"Name":"minecraft:oak_log","Properties":{"axis":"y"}}},
                "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves",
                                     "Properties":{"distance":"7","persistent":"false","waterlogged":"false"}}},
                "foliage_placer":{"type":"minecraft:)" + shape + R"(_foliage_placer","radius":2,"offset":0,"height":3},
                "minimum_size":{"type":"minecraft:two_layers_feature_size","lower_size":0,"limit":1,"upper_size":1},
                "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":5,"height_rand_b":0,"height_rand_a":)"
             + random + "}}}");
    }

    app::Config config(const char* game) {
        auto c = app::parse_config(
            "level-type=minecraft:flat\nlevel-seed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n"
            R"(generator-settings={"biome":"minecraft:plains","features":true,"lakes":false,"structure_overrides":[],)"
            R"("layers":[{"block":"minecraft:bedrock","height":1},{"block":"minecraft:dirt","height":3}]})" "\n");
        c.version = game;
        c.omit_pristine_columns = true;
        c.world = tmp.path / "world";
        c.packs.packs.push_back(pack);
        file("pack.mcmeta", std::string(R"({"pack":{"description":"Tree seam","pack_format":)") +
                             (c.bundle().protocol == 769 ? "61" : "81") + "}}");
        file("data/minecraft/worldgen/biome/plains.json",
             R"({"features":[[],[],[],[],[],[],[],[],[],["sample:seam"],[]],"has_precipitation":false,
                 "carvers":[],"temperature":0.8,"downfall":0.1,"spawners":{},"spawn_costs":{},
                 "effects":{"fog_color":15594544,"sky_color":10540543,"water_color":2584033,"water_fog_color":2316338}})");
        file("data/sample/worldgen/placed_feature/seam.json",
             R"({"feature":"sample:straight","placement":[{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        return c;
    }
};

CIRCUIT_TEST("uniform and weighted grove counts bind both the pack and a shared crown through recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture f;
        auto c = f.config(game);
        f.make_tree("0", "blob");
        const auto use = [&](std::string provider) {
            f.file("data/sample/worldgen/placed_feature/seam.json",
                   R"({"feature":"sample:straight","placement":[{"type":"minecraft:count","count":)" + provider +
                   R"(},{"type":"minecraft:in_square"},{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        };
        const auto pool = [](std::string entries) {
            return R"({"type":"minecraft:weighted_list","distribution":[)" + entries + "]}";
        };
        for (auto entries : {"", "null", R"({"data":0,"weight":0})", R"({"data":1,"weight":-1})",
                             R"({"data":1,"weight":1.5})", R"({"data":257,"weight":1})",
                             R"({"data":1,"weight":2147483647},{"data":0,"weight":1})",
                             R"({"data":1,"weight":1,"extra":1})", R"({"data":{},"weight":1})"}) {
            use(pool(entries));
            require(refuses_start([&] { World w(c, World::Open::play); }), "invalid weighted placement");
        }
        for (auto bad : {R"({"type":"minecraft:uniform","min_inclusive":1,"max_inclusive":0})",
                         R"({"type":"minecraft:uniform","min_inclusive":0,"max_inclusive":257})",
                         R"({"type":"minecraft:uniform","min_inclusive":0.5,"max_inclusive":1})",
                         R"({"type":"minecraft:uniform","min_inclusive":0,"max_inclusive":1,"extra":0})"}) {
            use(bad);
            require(refuses_start([&] { World w(c, World::Open::play); }), "invalid count interval");
        }

        constexpr BlockPos root{4094, -60, 7}, branch{4096, -58, 7};
        const std::string uniform = R"({"type":"minecraft:uniform","min_inclusive":0,"max_inclusive":6})";
        const auto weighted = pool(R"({"data":5,"weight":3},{"data":6,"weight":7})");
        for (const auto& provider : {uniform, weighted}) {
            c.world = f.tmp.path / (provider == uniform ? "interval" : "weighted");
            use(provider);
            WorldDump edited;
            {
                World w(c, World::Open::play);
                w.commands().admit(AddTicket{1200, chunk_of(branch), 0, TicketType::unknown, 33}).value();
                w.advance();
                w.save(1201);
                require(!state_at(w.engine().dump(), branch).is_air() && terrain_files(c) == 0,
                        "reconstruct the neighbouring second tree without loading its root");
                w.commands().admit(place(branch, blocks::glass())).value();
                w.advance();
                edited = w.engine().dump();
            }
            use(pool(R"({"data":6,"weight":7},{"data":5,"weight":3})"));
            require(refuses_start([&] { World w(c, World::Open::play); }), "the maximum alone cannot identify a pool");
            use(provider);
            {
                World w(c, World::Open::play);
                require(w.engine().dump() == edited && state_at(edited, branch) == blocks::glass(),
                        "journal applies after the deterministic baseline");
                w.commands().admit(AddTicket{1201, chunk_of(root), 0, TicketType::unknown, 33}).value();
                w.advance();
                w.save(1202);
                w.finish_check();
                require(!state_at(w.engine().dump(), root).is_air() && terrain_files(c) == 2,
                        "the fallback retains the loaded copy of the changed column");
                storage::PosixFilesystem fs;
                for (const auto& entry : std::filesystem::directory_iterator(c.world)) {
                    if (!entry.path().filename().string().starts_with("col-")) continue;
                    const auto bytes = fs.read_file(entry.path()).value();
                    const auto body = storage::detail::decode_column(bytes, {level, chunk_of(branch)},
                                                                     storage::detail::legacy_format);
                    require(body && std::ranges::any_of(body->blocks, [&](const auto& block) {
                        return block.first == branch && block.second == blocks::glass().raw();
                    }), "both generations store the glass and neither stores the unedited source");
                }
                w.save(1202);
                w.finish_check();
                require(terrain_files(c) == 1, "identical checkpoints share the single modified body");
            }
            World reopened(c, World::Open::play);
            require(state_at(reopened.engine().dump(), branch) == blocks::glass(), "reloading never puts the leaf back");
        }
    }
}

CIRCUIT_TEST("counted crowns cross a cold corner and keep one edit through journal replay and Anvil") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture f;
        auto c = f.config(game);
        f.make_tree("0", "blob");
        const auto use = [&](const std::string& prefix) {
            f.file("data/sample/worldgen/placed_feature/seam.json",
                   R"({"feature":"sample:straight","placement":[)" + prefix +
                   R"(,{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        };
        const auto count = [](const std::string& n) {
            return R"({"type":"minecraft:count","count":)" + n + "}";
        };
        const std::string square = R"({"type":"minecraft:in_square"})";
        for (auto bad : {"-1", "257", "0.5", "false", "{}", "\"4\""}) {
            use(count(bad) + "," + square);
            require(refuses_start([&] { World w(c, World::Open::play); }), "reject invalid attempt counts");
        }
        for (const auto& bad : {count("1"), square + "," + count("4"), count("4") + "," + count("1"),
                                count("4") + R"(,{"type":"minecraft:rarity_filter","chance":2})"}) {
            use(bad);
            require(refuses_start([&] { World w(c, World::Open::play); }), "require count, square, heightmap");
        }
        constexpr BlockPos root{4094, -60, -1}, limb{4096, -58, 0};
        use(count("0") + "," + square);
        {
            auto zero = c;
            zero.world = f.tmp.path / "bare";
            World w(zero, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(root), 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1001);
            require(state_at(w.engine().dump(), root).is_air() && terrain_files(zero) == 0, "no attempts");
        }
        use(count("4") + "," + square);
        const auto output = f.tmp.path / "anvil";
        WorldDump edited;
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(limb), 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1001);
            require(!state_at(w.engine().dump(), limb).is_air() && terrain_files(c) == 0,
                    "the third attempt in a diagonal column reaches this position");
            w.commands().admit(place(limb, blocks::glass())).value();
            w.advance();
            edited = w.engine().dump();
        }
        use(count("3") + "," + square);
        require(refuses_start([&] { World w(c, World::Open::play); }), "reject a different count before replay");
        use(count("4") + "," + square);
        {
            World w(c, World::Open::play);
            require(w.engine().dump() == edited && state_at(edited, limb) == blocks::glass(),
                    "rebuild the crown before recovering its edit");
            w.save(1002);
            require(terrain_files(c) == 1 && w.export_to(output).chunks == 1, "only the edited column exists");
        }
        c.world = f.tmp.path / "recovered";
        auto data = app::load_world_data(c);
        const auto report = app::import_from(c, *data, output, false);
        require(report.seed == 41 && terrain_files(c) == 1, "preserve the seed and the changed column");
        World w(c, World::Open::play);
        w.commands().admit(AddTicket{1100, chunk_of(root), 0, TicketType::unknown, 33}).value();
        w.commands().admit(AddTicket{1101, chunk_of(limb), 0, TicketType::unknown, 33}).value();
        w.advance();
        const auto both = w.engine().dump();
        require(!state_at(both, root).is_air() && state_at(both, limb) == blocks::glass(),
                "loading the trunk last leaves the changed corner intact");
    }
}

CIRCUIT_TEST("the tree rarity filter binds pack identity, spawn height and clipped forests after recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture fixture;
        auto c = fixture.config(game);
        fixture.make_tree("0", "blob");
        const auto use = [&](const std::string& prefix) {
            fixture.file("data/sample/worldgen/placed_feature/seam.json",
                R"({"feature":"sample:straight","placement":[)" + prefix +
                R"(,{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        };
        const auto filter = [](const std::string& chance) {
            return R"({"type":"minecraft:rarity_filter","chance":)" + chance + "}";
        };
        const std::string spread = R"({"type":"minecraft:in_square"})";
        for (auto invalid : {"-1", "0", "0.1", "2147483648", "true", "\"2\""}) {
            use(filter(invalid));
            require(refuses_start([&] { World w(c, World::Open::play); }), "invalid rarity filter");
        }
        for (const auto& bad : {spread + "," + filter("2"), filter("1") + "," + filter("3")}) {
            use(bad);
            require(refuses_start([&] { World w(c, World::Open::play); }), "unsupported placement order");
        }
        use(filter("3"));
        WorldDump saved;
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{0.5, -60., 0.5}, "a rejected origin has no crown at spawn");
            w.commands().admit(AddTicket{1001, {-2, -1}, 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1002);
            saved = w.engine().dump();
            require(!state_at(saved, {-32, -60, -16}).is_air() && terrain_files(c) == 0,
                    "an accepted tree needs no physical column");
        }
        {
            World w(c, World::Open::play);
            require(w.engine().dump() == saved && w.spawn().y == -60., "the same placement filter reopens");
        }
        use(filter("2"));
        require(refuses_start([&] { World w(c, World::Open::play); }), "a different chance cannot reroll a saved forest");
        use(filter("3") + "," + spread);
        c.world = fixture.tmp.path / "scattered";
        World w(c, World::Open::play);
        w.commands().admit(AddTicket{1001, {-2, -1}, 0, TicketType::unknown, 33}).value();
        w.advance();
        require(!state_at(w.engine().dump(), {-30, -60, -12}).is_air(), "offset draws follow the chance draw");
    }
}

CIRCUIT_TEST("a seeded blob pack keeps one edited column and never reuses a fancy crown on restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture fixture;
        auto c = fixture.config(game);
        fixture.make_tree("0", "blob");
        constexpr BlockPos edge{4095, -55, 0};
        constexpr auto level = DimensionId::overworld;
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(edge), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, edge) && !w.engine().block(level, edge)->is_air(),
                    "top row reaches west before the trunk loads");
            w.save(1001);
            require(terrain_files(c) == 0, "a clipped crown is fully reproducible");
            w.commands().admit(place(edge, blocks::glass())).value();
            w.advance();
            w.save(1001);
            require(terrain_files(c) == 1, "the one changed column has a payload");
        }
        {
            World w(c, World::Open::play);
            require(state_at(w.engine().dump(), edge) == blocks::glass(), "the checkpoint restores the edited branch");
            w.commands().admit(AddTicket{1001, {256, 0}, 0, TicketType::unknown, 33}).value();
            w.advance();
            // Startup drops the previous session's transient ticket.
            constexpr BlockPos trunk{4096, -56, 0};
            const auto snapshot = w.engine().dump();
            require(!state_at(snapshot, trunk).is_air() && state_at(snapshot, edge) == blocks::glass(),
                    "adjacent trunk generation never overwrites an edit in a cold column");
            w.commands().admit(AddTicket{1002, chunk_of(edge), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(w.engine().block(level, edge) == blocks::glass(), "reloading the branch keeps the edited block");
            w.save(1003);
            w.finish_check();
            require(terrain_files(c) == 2, "the fallback still owns the previous lifecycle of the edited branch");
            w.advance();
            w.save(1003);
            w.finish_check();
            require(terrain_files(c) == 1, "after rotation only the edited branch occupies a column file");
        }
        damage_latest_generation(c.world);
        {
            World w(c, World::Open::play);
            const auto restored = w.engine().dump();
            require(state_at(restored, edge) == blocks::glass() && !state_at(restored, {4096, -56, 0}).is_air(),
                    "the fallback and journal restore the edited branch and the regenerated trunk");
        }
        fixture.make_tree("0");
        require(refuses_start([&] { World w(c, World::Open::play); }), "a changed crown cannot replace its original pack");
    }
}

CIRCUIT_TEST("a fixed tree pack survives a cold seam edit and rejects a different generator before replay") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture fixture;
        auto c = fixture.config(game);
        for (auto invalid : {"12", "0.25", "true", "{}", "-1"}) {
            fixture.make_tree(invalid);
            require(refuses_start([&] { World w(c, World::Open::play); }) &&
                    !std::filesystem::exists(c.world / "manifest"), "refuse an unsupported tree before saving anything");
        }
        fixture.make_tree("11");
        auto seeded = c;
        seeded.world = fixture.tmp.path / "variable";
        constexpr BlockPos leaf{4095, -46, -1}, log{4096, -46, 0};
        WorldDump before;
        {
            World w(seeded, World::Open::play);
            require(w.spawn() == Vec3{0.5, -43., 0.5}, "the seed chooses a tree of height sixteen at the origin");
            w.commands().admit(AddTicket{1000, chunk_of(leaf), 0, TicketType::unknown, 33}).value();
            w.advance();
            before = w.engine().dump();
            require(!state_at(before, leaf).is_air(), "the tree in the next column extends over the saved seam");
            w.save(1001);
            require(terrain_files(seeded) == 0, "the seed suffices to rebuild an untouched crown");
        }
        seeded.seed = 999;
        {
            World w(seeded, World::Open::play);
            require(w.spawn() == Vec3{0.5, -43., 0.5} && state_at(w.engine().dump(), leaf) == state_at(before, leaf),
                    "reload takes the seed from the checkpoint");
            w.commands().admit(place(leaf, blocks::glass())).value();
            w.commands().admit(AddTicket{1001, chunk_of(log), 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1002);
            require(terrain_files(seeded) == 1, "a single edited branch is stored while its trunk is shared");
        }
        {
            World w(seeded, World::Open::play);
            const auto saved = w.engine().dump();
            require(state_at(saved, leaf) == blocks::glass() && !state_at(saved, log).is_air(),
                    "restoring the shared trunk preserves an edit in a separate column");
        }
        fixture.make_tree("7");
        require(refuses_start([&] { World w(seeded, World::Open::play); }), "growth bounds are part of the world identity");
        fixture.make_tree("0");
        constexpr auto level = DimensionId::overworld;
        constexpr BlockPos edited{4095, -56, -1}, trunk{4096, -56, 0};
        WorldDump expected;
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{0.5, -54., 0.5}, "spawn above the crown at the origin");
            w.commands().admit(AddTicket{1000, chunk_of(edited), 0, TicketType::unknown, 33}).value();
            w.advance();
            const auto& b = c.bundle();
            const auto leaves = registry::find_block(b.schema.content_release, "minecraft:oak_leaves").value();
            const std::array props{registry::Property{"distance", "2"}};
            require(w.engine().block(level, edited) == BlockState::registered(registry::state_of(leaves, props).value()),
                    "canopy before a separately explored trunk");
            w.save(1001);
            require(terrain_files(c) == 0, "no redundant column file for a pristine tree crossing a seam");
            w.commands().admit(place(edited, blocks::glass())).value();
            w.advance();
            w.save(1001);
            require(terrain_files(c) == 1, "the edited branch gets its own column file");
            w.commands().admit(AddTicket{1001, chunk_of(trunk), 0, TicketType::unknown, 33}).value();
            w.advance();
            expected = w.engine().dump();
            require(state_at(expected, edited) == blocks::glass() && !state_at(expected, trunk).is_air(),
                    "generating the other side never writes an edited neighbour");
        }
        auto bare = app::Config{};
        bare.world = c.world;
        bare.version = game;
        require(refuses_start([&] { World w(bare, World::Open::play); }), "the pack cannot be omitted");
        bare.packs = c.packs;
        {
            World w(bare, World::Open::play);
            require(w.spawn() == Vec3{0.5, -54., 0.5}, "spawn above the crown at the origin");
            require(expected == w.engine().dump(), "recover the same crown and a new column from the journal");
            w.save(1002);
            fixture.make_tree("0 ");
            require(refuses_start([&] { w.export_to(fixture.tmp.path / "copy"); }) &&
                    !std::filesystem::exists(fixture.tmp.path / "copy"), "no export without the matching pack");
            fixture.make_tree("0");
        }
        auto legacy = c;
        legacy.flat_features = false;
        require(refuses_start([&] { World w(legacy, World::Open::play); }), "cannot strip a feature on reopen");
        auto scatter = c;
        scatter.world = fixture.tmp.path / "scattered";
        constexpr auto source = "data/sample/worldgen/placed_feature/seam.json";
        constexpr auto in_square =
            R"({"feature":"sample:straight","placement":[{"type":"minecraft:in_square"},)"
            R"({"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})";
        fixture.file(source, in_square);
        constexpr BlockPos limb{-20, -56, 16}, root{-20, -60, 15};
        require(refuses_start([&] { World w(c, World::Open::play); }), "a saved origin tree cannot move");
        {
            World w(scatter, World::Open::play);
            require(w.spawn() == Vec3{0.5, -60., 0.5}, "spawn above the surface at the actual origin");
            w.commands().admit(AddTicket{1000, chunk_of(limb), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(!state_at(w.engine().dump(), limb).is_air(), "neighbouring tree crosses into an empty column");
            w.save(1001);
            require(terrain_files(scatter) == 0, "untouched scattered crowns can be rebuilt from the seed");
            w.commands().admit(place(limb, blocks::glass())).value();
            w.advance();
            w.save(1001);
            require(terrain_files(scatter) == 1, "only the changed column needs its own data");
        }
        scatter.seed = 42;
        {
            World w(scatter, World::Open::play);
            w.commands().admit(AddTicket{1001, chunk_of(root), 0, TicketType::unknown, 33}).value();
            w.advance();
            const auto& b = scatter.bundle();
            const auto log = registry::find_block(b.schema.content_release, "minecraft:oak_log").value();
            const auto state = w.engine().dump();
            require(state_at(state, limb) == blocks::glass() &&
                    state_at(state, root) == BlockState::registered(registry::block(log).default_state),
                    "extending the restored seed preserves an earlier change in another column");
        }
        fixture.file(source, R"({"feature":"sample:straight","placement":[{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        require(refuses_start([&] { World w(scatter, World::Open::play); }), "cannot silently drop the offset");
        auto bad = c;
        bad.world = fixture.tmp.path / "invalid";
        fixture.file(source, R"({"feature":"sample:straight","placement":[{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"},)"
                     R"({"type":"minecraft:in_square"}]})");
        require(refuses_start([&] { World w(bad, World::Open::play); }), "reject reversed modifiers");
        fixture.file(source, R"({"feature":"sample:straight","placement":[{"type":"minecraft:in_square","count":2},)"
                     R"({"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        require(refuses_start([&] { World w(bad, World::Open::play); }) && !std::filesystem::exists(bad.world / "manifest"),
                "reject extra modifiers before creating a save");
        fixture.file(source, R"({"feature":"sample:straight","placement":[{"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        fixture.make_tree("0 ");
        require(refuses_start([&] { World w(bare, World::Open::play); }), "pin the pack even with an empty journal");
    }
}

CIRCUIT_TEST("Anvil tree packs retain an edited crown and grow its missing neighbour from the imported seed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture f;
        auto c = f.config(game);
        f.make_tree("0");
        f.file("data/sample/worldgen/placed_feature/seam.json",
               R"({"feature":"sample:straight","placement":[{"type":"minecraft:in_square"},)"
               R"({"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})");
        const auto output = f.tmp.path / "anvil";
        constexpr BlockPos limb{-20, -56, 16}, root{-20, -60, 15};
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, chunk_of(limb), 0, TicketType::unknown, 33}).value();
            w.advance();
            require(!state_at(w.engine().dump(), limb).is_air(), "crown extends across a negative-coordinate seam");
            w.commands().admit(place(limb, blocks::glass())).value();
            w.advance();
            w.save(1001);
            require(w.export_to(output).chunks == 1, "write only the existing crown column");
        }
        auto data = app::load_world_data(c);
        c.world = f.tmp.path / "recovered";
        c.seed = 42;
        const auto report = app::import_from(c, *data, output, false);
        require(report.seed == 41 && report.flat_layers == c.flat_layers && terrain_files(c) == 1,
                "retain the seed, exact strata and the edited crown");
        app::Config bare;
        bare.version = game;
        bare.world = c.world;
        bare.packs = c.packs;
        bare.omit_pristine_columns = true;
        {
            World w(bare, World::Open::play);
            require(w.spawn() == Vec3{0.5, -60., 0.5}, "recreate the saved spawn from scattered trees");
            w.commands().admit(AddTicket{1100, chunk_of(root), 0, TicketType::unknown, 33}).value();
            w.commands().admit(AddTicket{1101, chunk_of(limb), 0, TicketType::unknown, 33}).value();
            w.advance();
            const auto state = w.engine().dump();
            const auto log = registry::find_block(c.bundle().schema.content_release, "minecraft:oak_log").value();
            require(state_at(state, root) == BlockState::registered(registry::block(log).default_state) &&
                    state_at(state, limb) == blocks::glass(), "new roots respect old edits");
            w.save(1102);
            w.finish_check();
            // The fallback generation still references the sleeping copy
            // of the edited column, alongside its newly loaded revision.
            require(terrain_files(bare) == 2, "retain the previous and current edited column revisions");
            w.advance();
            w.save(1102);
            w.finish_check();
            require(terrain_files(bare) == 1, "after rotation only the active edited crown needs a payload");
        }
        World w(bare, World::Open::existing);
        require(w.export_to(f.tmp.path / "again").chunks == 2, "a recovered preset exports both columns");
    }
}

CIRCUIT_TEST("Anvil tree conversion rejects missing selections, changed layers and changed pack bytes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        FlatTreeFixture f;
        auto c = f.config(game);
        f.make_tree("11");
        const auto output = f.tmp.path / "known";
        {
            World w(c, World::Open::play);
            w.commands().admit(AddTicket{1000, {0, 0}, 0, TicketType::unknown, 33}).value();
            w.advance();
            w.save(1001);
            w.export_to(output);
        }
        const auto data = app::load_world_data(c);
        c.world = f.tmp.path / "back";
        const auto rejected = [&](const auto& other) {
            return refuses_start([&] { app::import_from(other, *data, output, true); }) &&
                   !std::filesystem::exists(other.world / "manifest");
        };
        auto wrong = c;
        wrong.flat_features = false;
        require(rejected(wrong), "a plain flat reader cannot strip features from a packed world");
        wrong = c;
        wrong.flat_layers.back().height++;
        require(rejected(wrong), "the layers must match before any checkpoint is published");
        c.seed = 42;
        const auto report = app::import_from(c, *data, output, false);
        require(report.seed == 41 && terrain_files(c) == 0, "reconstruct a complete unchanged tree");
        {
            World w(c, World::Open::play);
            require(w.spawn() == Vec3{0.5, -43., 0.5}, "the seed controls the top of the tree");
        }
        c.world = f.tmp.path / "wrong";
        const auto placed = output / "datapacks/sample/data/sample/worldgen/placed_feature/seam.json";
        std::ofstream(placed, std::ios::app) << " ";
        require(rejected(c), "a changed tree resource cannot be substituted");
    }
}

namespace {
// A world of either version and rule generation for the recovery cases.
app::Config recovery_config(const char* version, int rules, const std::filesystem::path& path) {
    auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=20\ngame-rule.spawnChunkRadius=0\n");
    c.version = version;
    c.world = path;
    if (rules >= 13) c.set("entity-namespace", ns);
    if (rules >= 14) c.set("player-rules", rules == 15 ? "v15" : "true");
    return c;
}

std::map<std::string, std::string> files_of(const std::filesystem::path& world) {
    std::map<std::string, std::string> out;
    for (const auto& entry : std::filesystem::directory_iterator(world)) {
        std::ifstream in(entry.path(), std::ios::binary);
        out[entry.path().filename().string()] = {std::istreambuf_iterator<char>(in), {}};
    }
    out.erase("session.lock");
    return out;
}

std::size_t rejected_files(const std::filesystem::path& world) {
    std::size_t count = 0;
    for (const auto& [name, _] : files_of(world)) count += name.starts_with("rejected-");
    return count;
}

std::string startup_error(const app::Config& c, const server::ServerData& data, World::Open mode = World::Open::play) {
    try {
        World w(c, data, mode);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

// The day time cannot pass this value, so this input deterministically fails.
constexpr SetDayTime fatal{std::numeric_limits<std::int64_t>::max()};

CIRCUIT_TEST("server restarts at the last good tick after an input the simulation cannot execute") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {12, 13, 14, 15}) {
            Temp directory;
            const auto c = recovery_config(version, rules, directory.path);
            const auto data = server::load_server_data(c.bundle(), {}).value();
            WorldDump good;
            std::uint64_t admission{};
            {
                World w(c, data, World::Open::play);
                w.commands().admit(ticket(1000, {}, 0)).value();
                w.advance();
                w.commands().admit(place({4, 1, 4}, blocks::glass())).value();
                w.advance();
                good = w.engine().dump();
                w.commands().admit(place({5, 1, 4}, blocks::glass())).value();
                w.commands().admit(fatal).value();
                admission = w.commands().next_admission();
                bool failed = false;
                try {
                    w.advance();
                } catch (const std::overflow_error&) {
                    failed = true;
                }
                require(failed, "the live tick fails after its input is logged");
            }
            const auto crashed = files_of(c.world);
            {
                World reader(c, data, World::Open::existing);
                require(reader.engine().dump() == good, "a reader sees the last good tick");
            }
            require(files_of(c.world) == crashed, "a reader keeps the log as it is");
            {
                World w(c, data, World::Open::play);
                require(w.engine().dump() == good, "exactly the state before the input");
                require(w.commands().next_admission() >= admission, "no admission is used twice");
                require(rejected_files(c.world) == 3, "the input, the state before it and the reason are kept");
                w.commands().admit(place({6, 1, 4}, blocks::glass())).value();
                w.advance();
                good = w.engine().dump();
            }
            // Neither the log nor the fallback generation reaches the input.
            require(startup_error(c, data, World::Open::existing).empty(), "restart");
            damage_latest_generation(c.world);
            World w(c, data, World::Open::play);
            require(w.engine().dump() == good && rejected_files(c.world) == 3, "fallback and exact replay of the new history");
        }
    }
}

CIRCUIT_TEST("server keeps the acknowledged prefix of a tick whose last input cannot be executed") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        auto c = recovery_config(version, 15, directory.path);
        c.offline = c.allow_local_commands = true;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        constexpr PlayerKey alex{4, 2};
        const auto move = [&](World& w) {
            w.commands().admit(PlayerPresence{alex, {9.5, 1., 9.5}}).value();
            const auto group = w.apply_teleports(1100);
            require(group && w.has_open_tick(), "the relocation is synced and acknowledged");
        };
        WorldDump expected;
        {
            Temp other;
            auto same = c;
            same.world = other.path;
            World w(same, data, World::Open::play);
            w.commands().admit(PlayerPresence{alex, {.5, 1., .5}}).value();
            w.advance();
            move(w);
            w.advance();
            expected = w.engine().dump();
        }
        {
            World w(c, data, World::Open::play);
            w.commands().admit(PlayerPresence{alex, {.5, 1., .5}}).value();
            w.advance();
            move(w);
            w.commands().admit(fatal).value();
            bool failed = false;
            try {
                w.advance();
            } catch (const std::overflow_error&) {
                failed = true;
            }
            require(failed, "the tail fails");
        }
        World w(c, data, World::Open::play);
        require(w.engine().time() == expected.time && w.engine().dump() == expected, "the tick closes with its acknowledged prefix alone");
        require(rejected_files(c.world) == 3, "the tail is kept");
    }
}

CIRCUIT_TEST("server refuses to drop logged input without proof that it is the last one and at fault") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        const auto c = recovery_config(version, 13, directory.path);
        const auto data = server::load_server_data(c.bundle(), {}).value();
        {
            World w(c, data, World::Open::play);
            w.advance();
            w.save(1000, World::SavePoint::shutdown);
        }
        storage::PosixFilesystem fs;
        const auto rewrite = [&](auto edit, std::initializer_list<TickInput> inputs) {
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id), c.entity_namespace);
            auto r = dir.recover().value().value();
            require(r.inputs.empty(), "a clean base");
            edit(r.checkpoint.state);
            dir.checkpoint_columns(r.checkpoint).value();
            for (const auto& in : inputs) dir.append(in, true).value();
        };
        const auto nothing = [](WorldDump&) {};
        const auto refuses = [&](std::string_view text) {
            const auto before = files_of(c.world);
            const auto error = startup_error(c, data);
            require(error.contains(text), std::format("expected \"{}\": {}", text, error));
            require(files_of(c.world) == before, "a refusal changes no file");
        };
        const auto original = directory.path.string() + "-copy";
        std::filesystem::copy(c.world, original);
        const auto reset = [&] {
            std::filesystem::remove_all(c.world);
            std::filesystem::copy(original, c.world);
        };
        rewrite(nothing, {{2, {{900, fatal}}}, {3, {}}});
        refuses("log continues to tick 3");
        reset();
        rewrite([](WorldDump& d) { d.day_time = fatal.time; }, {{2, {}}});
        refuses("even without input");
        reset();
        // An unreadable log is an I/O error, not a bad input.
        rewrite(nothing, {{2, {{900, fatal}}}});
        std::filesystem::path log;
        for (const auto& entry : std::filesystem::directory_iterator(c.world))
            if (entry.path().filename().string().starts_with("wal-")) log = std::max(log, entry.path());
        std::filesystem::permissions(log, std::filesystem::perms::none);
        if (::access(log.c_str(), R_OK) != 0) {
            const auto error = startup_error(c, data);
            require(error.contains("cannot read"), "report the I/O error: " + error);
        }
        std::filesystem::permissions(log, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        require(rejected_files(c.world) == 0, "nothing set aside so far");
        require(startup_error(c, data).empty() && rejected_files(c.world) == 3, "the same log opens once it is readable");
        std::filesystem::remove_all(original);
    }
}

CIRCUIT_TEST("server restarts with a zero-filled log tail and after a failed save") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {12, 13, 14, 15}) {
            Temp directory;
            const auto c = recovery_config(version, rules, directory.path);
            const auto data = server::load_server_data(c.bundle(), {}).value();
            WorldDump last;
            std::filesystem::path log;
            {
                World w(c, data, World::Open::play);
                w.commands().admit(ticket(1000, {}, 0)).value();
                for (int i = 0; i < 25; ++i) {
                    w.commands().admit(place({i % 16, 2, 3}, blocks::glass())).value();
                    w.advance();
                }
                last = w.engine().dump();
                // No new file can be created, so the save fails and the
                // server would end here. The log itself stays writable.
                std::filesystem::permissions(c.world, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
                bool failed = false;
                try {
                    w.save(1100);
                } catch (const std::runtime_error&) {
                    failed = true;
                }
                std::filesystem::permissions(c.world, std::filesystem::perms::owner_all);
                require(failed || ::geteuid() == 0, "the save reports the error");
            }
            for (const auto& entry : std::filesystem::directory_iterator(c.world))
                if (entry.path().filename().string().starts_with("wal-")) log = std::max(log, entry.path());
            {
                std::ofstream tail(log, std::ios::binary | std::ios::app);
                tail << std::string(512, '\0');
                require(tail.good(), "extend the log");
            }
            World w(c, data, World::Open::play);
            require(w.engine().dump() == last, "every logged tick");
            w.advance();
        }
    }
}

CIRCUIT_TEST("server creates its world again if power failed before the first manifest") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        const auto c = recovery_config(version, 14, directory.path / "world");
        const auto data = server::load_server_data(c.bundle(), {}).value();
        { World w(c, data, World::Open::play); }
        std::filesystem::remove(c.world / "manifest");
        const auto wal = c.world / storage::segment_name(0, 1);
        std::ofstream(c.world / ("col-" + std::string(64, 'a') + ".bin.tmp")) << "partial";
        std::ofstream(c.world / "manifest.tmp") << "circuit-world 2\n";
        require(startup_error(c, data).empty() && std::filesystem::exists(c.world / "manifest"), "nothing had been saved yet");
        require(!std::filesystem::exists(c.world / ("col-" + std::string(64, 'a') + ".bin.tmp")), "leftovers are removed");
        // The same files with logged input had a manifest once.
        {
            World w(c, data, World::Open::play);
            w.advance();
        }
        std::filesystem::remove(c.world / "manifest");
        const auto before = files_of(c.world);
        require(startup_error(c, data).contains("manifest") && files_of(c.world) == before, "a lost manifest is not a new world");
        for (const auto& entry : std::filesystem::directory_iterator(c.world))
            if (entry.path().filename() != "session.lock") std::filesystem::remove(entry.path());
        std::ofstream(wal, std::ios::binary) << std::string(16, '\0') << "input";
        require(startup_error(c, data).contains("manifest"), "a first log that holds input");
        std::filesystem::remove(wal);
        std::ofstream(c.world / "session.lock", std::ios::binary) << "\xE2\x98\x83";
        require(startup_error(c, data).contains("manifest"), "another game's lock file");
    }
}

CIRCUIT_TEST("access lists may lie in a world directory before its first start") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        const auto c = recovery_config(version, 14, directory.path / "world");
        const auto data = server::load_server_data(c.bundle(), {}).value();
        std::filesystem::create_directories(c.world);
        std::ofstream(c.world / "ops.json") << "[]";
        std::ofstream(c.world / "notes.txt") << "mine";
        require(startup_error(c, data).contains("manifest"), "an unknown file belongs to something else");
        std::filesystem::remove(c.world / "notes.txt");
        require(startup_error(c, data).empty() && std::filesystem::exists(c.world / "manifest"), "a new world beside the list");
        require(std::filesystem::file_size(c.world / "ops.json") == 2, "the list stays");
    }
}
} // namespace
