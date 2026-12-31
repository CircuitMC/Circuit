// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../support/bundle_fixture.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr PlayerKey actor{1, 9};
constexpr std::uint32_t next_ticket = 1040;
const ItemStack milk{items::milk_bucket, 1};
using Updates = std::vector<runtime::CommandSlot>;

struct TemporaryWorld {
    std::filesystem::path path;
    TemporaryWorld() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-prefix-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary world");
        path = name;
    }
    ~TemporaryWorld() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    std::string manifest() const {
        std::ifstream file(path / "manifest", std::ios::binary);
        require(file.good(), "read the published manifest");
        return {std::istreambuf_iterator<char>(file), {}};
    }
};

app::Config player_world(const char* version) {
    auto config = app::parse_config("floor-y=-61\nseed=41\nlog-sync-ticks=20\ngame-rule.spawnChunkRadius=0\n");
    config.version = version;
    config.set("entity-namespace", "63f9ab5a-38ea-4024-b27d-e4754881f540");
    config.player_rules = true;
    return config;
}

void setup(World& world) {
    world.commands().admit(ticket(1030, {}, 0)).value();
    world.advance();
    world.commands().admit(PlayerPresence{actor, {0.5, -60, 0.5}}).value();
    world.commands().admit(PlayerMode{actor, 0}).value();
    world.commands().admit(SpawnAnimal{AnimalSpecies::cow, {0.5, -60, 1.5}}).value();
    world.commands().admit(SetPlayerSlot{actor, 36, {items::bucket, 16}}).value();
    world.advance();
    const auto animal = world.engine().entity(DimensionId::overworld, {1});
    require(animal && world.entity_occupied({animal->uuid.high, animal->uuid.low}), "stationary cow is reserved");
    require(world.engine().time() == 2 && world.pending_commands() == 0, "ready for a third tick");
}

void pose(World& world) {
    world.commands().admit(PlayerSneak{actor}).value();
    world.commands().admit(PlayerMove{actor, {0.5, -60, 0.5}, 0, 0, true}).value();
    world.commands().admit(PlayerResume{actor, 0}).value();
}

void use(World& world) {
    world.commands().admit(PlayerUseAnimal{actor, {1}, 0, true}).value();
}

void first_group(World& world) {
    pose(world);
    require(!world.apply_frozen(next_ticket) && world.pending_commands() == 3, "hold the entire earlier input");
    require(!world.has_open_tick(), "pose alone leaves the tick closed");
    use(world);
    const auto result = world.apply_frozen(next_ticket);
    require(result && result->admitted.size() == 4 && result->receipt.target == 3 && result->receipt.first_root == 0,
            "the complete first group is authoritative");
    require(result->receipt.slots == Updates{{actor, 36, {items::bucket, 15}}, {actor, 37, milk}}, "intermediate count");
    require(world.has_open_tick() && world.engine().time() == 2 && world.pending_commands() == 4, "prefix budget");
    require(world.read_engine().player(actor)->slots[36] == ItemStack{items::bucket, 16}, "read view still exposes the closed tick");
    require(!world.apply_frozen(next_ticket), "no duplicate result on an idle turn");
}

void second_group(World& world) {
    use(world);
    const auto result = world.apply_frozen(next_ticket);
    require(result && result->admitted.size() == 1 && result->receipt.first_root == 4, "continuing root");
    require(result->receipt.slots == Updates{{actor, 36, {items::bucket, 14}}, {actor, 38, milk}}, "second result");
    require(world.pending_commands() == 5 && world.engine().time() == 2, "the command budget spans both groups");
}

CIRCUIT_TEST("frozen hand actions use complete input groups and never duplicate the tail") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto conf = player_world(id);
        const auto data = server::load_server_data(conf.bundle(), {}).value();
        for (const bool open : {false, true}) {
            World split(conf, data, World::Open::play);
            World whole(conf, data, World::Open::play);
            setup(split);
            setup(whole);
            if (open) {
                first_group(split);
                second_group(split);
                pose(whole);
                use(whole);
                use(whole);
            }
            for (auto* w : {&split, &whole}) {
                w->commands().admit(SetGameRule{"spawnChunkRadius", 1}).value();
                use(*w);
            }
            require(!split.apply_frozen(next_ticket), "block the entire group behind an unsupported predecessor");
            for (auto* w : {&split, &whole}) {
                w->commands().admit(SetGameRule{"spawnChunkRadius", 2}).value();
                use(*w);
            }
            require(!split.apply_frozen(next_ticket), "a later request cannot overtake deferred work");
            require(split.pending_commands() == (open ? 9u : 4u), "no lost command");
            whole.advance();
            split.advance();
            require(!split.has_open_tick() && split.pending_commands() == 0 && split.engine().time() == 3, "one closure");
            require(split.engine().dump() == whole.engine().dump() && split.engine().events() == whole.engine().events(),
                    "deferred inputs, spawn ticket and outputs match the ordinary call");
            require(split.engine().changes() == whole.engine().changes() &&
                    split.engine().persistence() == whole.engine().persistence() &&
                    split.commands().next_admission() == whole.commands().next_admission(), "close all projections together");
            require(&split.read_engine() == &split.engine(), "back to the current tick");
        }
    }
}

CIRCUIT_TEST("prefix activation and closed tails survive reopens exactly once") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto memory = player_world(id);
        const auto data = server::load_server_data(memory.bundle(), {}).value();
        for (int last = 1; last <= 4; ++last) {
            TemporaryWorld dir;
            auto disk = memory;
            disk.world = dir.path;
            World reference(memory, data, World::Open::play);
            setup(reference);
            pose(reference);
            use(reference);
            if (last >= 2) use(reference);
            if (last == 4) reference.commands().admit(SetDayTime{77}).value();
            reference.advance();
            {
                World active(disk, data, World::Open::play);
                setup(active);
                active.save(next_ticket);
                require(!dir.manifest().contains("wal19 "), "ordinary start and save preserve the previous log");
                first_group(active);
                const auto first = dir.manifest();
                require(first.contains("wal19 "), "the first durable prefix activates the new history");
                bool refused = false;
                try { active.save(next_ticket); } catch (const std::logic_error&) { refused = true; }
                require(refused && first == dir.manifest(), "cannot discard an open group at a checkpoint");
                if (last >= 2) second_group(active);
                if (last == 4) active.commands().admit(SetDayTime{77}).value();
                if (last >= 3) {
                    active.advance();
                    require(active.engine().dump() == reference.engine().dump(), "empty and nonempty tails");
                }
                // Release the directory without saving. The first two runs
                // have no close frame or normal shutdown record.
            }
            for (int reopen = 0; reopen != 2; ++reopen) {
                World recovered(disk, data, World::Open::existing);
                require(recovered.engine().dump() == reference.engine().dump(), "one recovered tick with no repeated output");
                require(!recovered.pending_commands() && !recovered.has_open_tick(), "no old client work to publish");
                require(recovered.commands().next_admission() == reference.commands().next_admission(), "resume the correct admission");
            }
            {
                World started(disk, data, World::Open::play);
                require(started.engine().dump() == reference.engine().dump(), "startup cleanup is deferred until the next tick");
                started.advance();
                started.save(next_ticket, World::SavePoint::shutdown);
            }
            World latest(disk, data, World::Open::existing);
            require(latest.engine().time() == 4 && latest.engine().player(actor)->slots == reference.engine().player(actor)->slots,
                    "player possessions survive clean shutdown after prefix recovery");
            require(dir.manifest().contains("wal19 "), "the next save cannot downgrade an activated world");
        }
    }
}

CIRCUIT_TEST("a frozen prefix shares one admission budget with staged input and the closing tail") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = player_world(id);
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World world(config, data, World::Open::prepare);
        bool refused = false;
        try {
            (void)world.apply_frozen(next_ticket);
        } catch (const std::logic_error&) {
            refused = true;
        }
        require(refused, "startup precedes all command groups");
        world.start();
        setup(world);
        auto& queue = world.commands();
        const auto previous = queue.next_admission();
        first_group(world);
        pose(world);
        require(!world.apply_frozen(next_ticket) && world.pending_commands() == 7, "an unconfirmed pose also counts");
        const auto animal = world.read_engine().entity(DimensionId::overworld, {1});
        require(animal && world.entity_occupied({animal->uuid.high, animal->uuid.low}), "the live UUID stays occupied");

        const auto first = queue.next_admission();
        const auto available = World::command_capacity - 7;
        for (std::size_t n = 0; n < available; ++n)
            require(queue.admit(SetDayTime{77}).value() == first + n, "capacity must include every staged root");
        const auto over = queue.admit(SetDayTime{78});
        require(!over && over.error() == ErrorCode::capacity_exceeded && queue.next_admission() == previous + World::command_capacity,
                "an extra command cannot use the open prefix budget");
        require(!queue.cancel(previous), "cannot retract an acknowledged group");
        for (std::size_t n = 0; n < available; ++n) require(queue.cancel(first + n), "discard uncommitted tail");
        use(world);
        const auto last = world.apply_frozen(next_ticket);
        require(last && last->receipt.first_root == 4 && last->admitted.size() == 4 &&
                last->admitted.back().admission == first + available, "gaps in admissions are independent of root order");
        world.advance();
        require(world.pending_commands() == 0 && world.engine().time() == 3, "close the staged pose with the later action");
        require(world.engine().player(actor)->slots[36] == ItemStack{items::bucket, 14}, "both groups executed");
        for (std::size_t n = 0; n < World::command_capacity; ++n)
            require(queue.admit(SetDayTime{80}).has_value(), "the next tick has a fresh budget");
        require(!queue.admit(SetDayTime{81}), "the next tick still has a limit");
    }
}

CIRCUIT_TEST("legacy commands stay deferred even when followed by a current hand use") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = player_world(id);
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World world(config, data, World::Open::play);
        setup(world);
        world.commands().admit(PlayerUseAnimal{actor, {1}, 0, false}).value();
        use(world);
        require(!world.apply_frozen(next_ticket) && !world.has_open_tick() && world.pending_commands() == 2,
                "the recorded non-inspecting interaction blocks the group");
        world.advance();
        require(world.engine().time() == 3 && world.engine().player(actor)->slots[36] == ItemStack{items::bucket, 14},
                "legacy and new commands execute in order at advancement");

        auto old_config = config;
        old_config.player_rules = false;
        const auto old_data = server::load_server_data(old_config.bundle(), {}).value();
        World old(old_config, old_data, World::Open::play);
        old.commands().admit(SetDayTime{34}).value();
        const auto pending = old.commands().size();
        require(!old.apply_frozen(next_ticket) && old.commands().size() == pending && !old.has_open_tick(),
                "non-player worlds keep every ordinary input in their queue");
        old.advance();
        require(!old.pending_commands() && old.engine().time() == 1, "the ordinary clock still advances");
    }
}

CIRCUIT_TEST("a later prefix survives a checkpoint and recovers only its durable commands") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto config = player_world(id);
        config.autosave = 3;
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World reference(config, data, World::Open::play);
        setup(reference);
        pose(reference);
        use(reference);
        reference.advance();
        use(reference);
        reference.advance();
        const auto expected = reference.engine().dump();
        TemporaryWorld dir;
        config.world = dir.path;
        {
            World world(config, data, World::Open::play);
            setup(world);
            first_group(world);
            world.advance();
            world.save_if_due(next_ticket, true);
            world.finish_check();
            const auto checkpoint = dir.manifest();
            require(checkpoint.contains("wal19 "), "autosave retains prefix format");
            use(world);
            const auto later = world.apply_frozen(next_ticket);
            require(later && later->receipt.target == 4 && later->receipt.first_root == 0 &&
                    later->receipt.slots == Updates{{actor, 36, {items::bucket, 14}}, {actor, 38, milk}},
                    "the first receipt of the next tick starts at root zero");
            world.commands().admit(SetDayTime{929}).value();
            require(!world.apply_frozen(next_ticket), "no acknowledgement for the ordinary tail");
            bool refused = false;
            try {
                world.save_if_due(next_ticket, true);
            } catch (const std::logic_error&) {
                refused = true;
            }
            require(refused && checkpoint == dir.manifest(), "no autosave of the open tick");
        }
        for (int reopen = 0; reopen < 2; ++reopen) {
            World recovered(config, data, World::Open::existing);
            require(recovered.engine().dump() == expected, "no execution of the tail without a log record");
            require(recovered.commands().next_admission() == reference.commands().next_admission(), "resume at the durable bound");
        }
    }
}

CIRCUIT_TEST("a damaged activation checkpoint replays the prior ordinary log and the confirmed prefix once") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto config = player_world(id);
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World expected(config, data, World::Open::play);
        setup(expected);
        pose(expected);
        use(expected);
        use(expected);
        expected.advance();

        TemporaryWorld dir;
        config.world = dir.path;
        TemporaryWorld target;
        const auto unpublished = target.path / "export";
        {
            World server(config, data, World::Open::play);
            setup(server);
            const auto before = server.session_state();
            first_group(server);
            second_group(server);
            require(server.session_state() == before, "a fresh session cannot see intermediate inventory");
            bool refused = false;
            try {
                (void)server.export_to(unpublished);
            } catch (const std::logic_error&) {
                refused = true;
            }
            require(refused && !std::filesystem::exists(unpublished), "an open tick cannot be exported");
            // There was no explicit save between setup and the first prefix.
            // The previous checkpoint must recover the two ordinary ticks.
        }
        const auto manifest = dir.manifest();
        const std::string header = "\ncheckpoint ";
        auto start = manifest.find(header);
        require(start != std::string::npos && manifest.contains("\nprevious ") && manifest.contains("\nwal19 "),
                "both checkpoints and the activation boundary are present");
        start += header.size();
        const auto name = manifest.substr(start, manifest.find(' ', start) - start);
        require(name.starts_with("gen-") && name.ends_with(".bin") && name.find('/') == std::string::npos,
                "select the active column generation");
        std::filesystem::resize_file(dir.path / name, 0);

        for (int reopen = 0; reopen != 2; ++reopen) {
            World fallback(config, data, World::Open::existing);
            require(fallback.engine().dump() == expected.engine().dump() &&
                    fallback.commands().next_admission() == expected.commands().next_admission(),
                    "ordinary history and complete groups survive checkpoint fallback");
        }
    }
}

CIRCUIT_TEST("saving a frozen pose does not acknowledge it or block later prefix recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto memory = player_world(id);
        const auto data = server::load_server_data(memory.bundle(), {}).value();
        for (bool confirm : {false, true}) {
            TemporaryWorld dir;
            auto disk = memory;
            disk.world = dir.path;
            World whole(memory, data, World::Open::play);
            setup(whole);
            pose(whole);
            if (confirm) {
                use(whole);
                whole.advance();
            }
            {
                World active(disk, data, World::Open::play);
                setup(active);
                pose(active);
                require(!active.apply_frozen(next_ticket) && active.pending_commands() == 3, "staged movement only");
                active.save(next_ticket);
                require(!dir.manifest().contains("wal19 ") && active.pending_commands() == 3, "no early activation");
                if (confirm) {
                    use(active);
                    const auto group = active.apply_frozen(next_ticket);
                    require(group && group->admitted.size() == 4 && group->receipt.slots.size() == 2,
                            "the saved admission cursor did not cut off an earlier staged command");
                    require(dir.manifest().contains("wal19 "), "first acknowledged interaction");
                }
            }
            World recovered(disk, data, World::Open::existing);
            require(recovered.engine().dump() == whole.engine().dump() && !recovered.pending_commands(),
                    "recover all and only confirmed inputs");
            require(recovered.commands().next_admission() == whole.commands().next_admission(),
                    "unused admissions at a save remain reserved");
        }
    }
}

CIRCUIT_TEST("a rejected frozen use keeps its root without producing an inventory receipt") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = player_world(id);
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World active(config, data, World::Open::play);
        World whole(config, data, World::Open::play);
        for (auto* w : {&active, &whole}) {
            setup(*w);
            w->commands().admit(PlayerUseAnimal{actor, {9999}, 0, true}).value();
        }
        const auto refused = active.apply_frozen(next_ticket);
        require(refused && refused->receipt.slots.empty() && refused->receipt.first_root == 0,
                "a request for a missing entity makes no slot change");
        require(std::ranges::count(refused->receipt.events, TraceKind::command_rejected, &TraceRecord::kind) == 1,
                "exactly one failure in command order");
        for (auto* w : {&active, &whole}) use(*w);
        const auto success = active.apply_frozen(next_ticket);
        require(success && success->receipt.first_root == 1 && success->receipt.slots.size() == 2,
                "the next action follows the failed root");
        for (auto* w : {&active, &whole}) {
            w->commands().admit(PlayerPresence{actor, {16.5, -60, 0.5}}).value();
            use(*w);
        }
        require(!active.apply_frozen(next_ticket) && active.pending_commands() == 4, "a teleport blocks immediate handoff");
        require(active.read_engine().player(actor)->slots[36] == ItemStack{items::bucket, 16},
                "ordinary session reads stay on the last complete tick");
        active.advance();
        whole.advance();
        require(active.engine().dump() == whole.engine().dump() && active.engine().events() == whole.engine().events() &&
                active.engine().changes() == whole.engine().changes(), "close once, with the same rejections and hand changes");
        active.save(next_ticket, World::SavePoint::shutdown);
        bool stopped = false;
        try { (void)active.apply_frozen(next_ticket); } catch (const std::logic_error&) { stopped = true; }
        require(stopped, "no further command groups after shutdown");
    }
}

CIRCUIT_TEST("the first durable hand action omits untouched terrain and reopens even when sharing is off") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        TemporaryWorld dir;
        auto config = player_world(id);
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World whole(config, data, World::Open::play);
        setup(whole);
        pose(whole);
        use(whole);
        whole.advance();
        config.world = dir.path;
        config.omit_pristine_columns = true;
        {
            World active(config, data, World::Open::play);
            setup(active);
            first_group(active);
            require(dir.manifest().contains("wal19 "), "prefix and generation published together");
            std::size_t payloads{};
            for (const auto& f : std::filesystem::directory_iterator(config.world))
                if (f.path().filename().string().starts_with("col-") && f.path().extension() == ".bin") ++payloads;
            require(payloads == 1 && active.read_engine().dump().overworld().chunks.size() > 1,
                    "the cow requires a payload, adjacent unchanged terrain does not");
        }
        config.omit_pristine_columns = false;
        for (int trial = 0; trial < 2; ++trial) {
            World replay(config, data, World::Open::existing);
            require(replay.engine().dump() == whole.engine().dump(), "exact stripped terrain and one closed interaction");
        }
    }
}

CIRCUIT_TEST("a committed local teleport moves the player only once and cannot close the clock early") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto config = player_world(id);
        config.offline = true;
        config.allow_local_commands = true;
        const auto data = server::load_server_data(config.bundle(), {}).value();
        World early(config, data, World::Open::play);
        World ordinary(config, data, World::Open::play);
        for (auto* w : {&early, &ordinary}) {
            setup(*w);
            w->commands().admit(AddTicket{1032, {}, 2, TicketType::player_loading, 31}).value();
            w->commands().admit(AddTicket{1033, {}, 0, TicketType::player_simulation, 29}).value();
            w->advance();
        }
        for (const Vec3 target : {Vec3{1.5, -60, 1.5}, Vec3{-512.5, -60, -32.5}, Vec3{.5, -60, .5}}) {
            const auto at = chunk_of(block_of(target));
            const auto moved = at != chunk_of(block_of(early.read_engine().player(actor)->avatar->position));
            for (auto* w : {&early, &ordinary}) {
                if (moved) {
                    w->commands().admit(RemoveTicket{1032}).value();
                    w->commands().admit(RemoveTicket{1033}).value();
                    w->commands().admit(AddTicket{1032, at, 2, TicketType::player_loading, 31}).value();
                    w->commands().admit(AddTicket{1033, at, 0, TicketType::player_simulation, 29}).value();
                }
                w->commands().admit(PlayerPresence{actor, target}).value();
            }
            const auto time = early.engine().time();
            const auto group = early.apply_teleports(next_ticket);
            require(group && group->receipt.target == time + 1 && group->receipt.first_root == 0 &&
                    group->admitted.size() == (moved ? 5U : 1U) && early.has_open_tick() &&
                    early.pending_commands() == group->admitted.size() && early.engine().time() == time,
                    "one synchronous group with a closed public clock");
            require(!early.apply_teleports(next_ticket), "an empty interval never produces a repeated receipt");
            bool unreadable{};
            try { (void)early.read_engine(); }
            catch (const std::logic_error&) { unreadable = true; }
            require(unreadable, "no snapshot of an intermediate command phase");
            ordinary.advance();
            early.advance();
            require(early.read_engine().dump() == ordinary.read_engine().dump() &&
                    early.engine().events() == ordinary.engine().events() &&
                    early.read_engine().player(actor)->avatar->position == target &&
                    !early.has_open_tick() && !early.pending_commands(), "tickets and player state match the full tick");
        }
    }
}

CIRCUIT_TEST("a mixed command batch stays cancellable and never publishes a partial relocation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            auto c = player_world(id);
            c.offline = true;
            c.allow_local_commands = enabled;
            const auto data = server::load_server_data(c.bundle(), {}).value();
            World w(c, data, World::Open::play);
            setup(w);
            const auto original = w.read_engine().dump();
            const auto move = w.commands().admit(PlayerPresence{actor, {5.5, -60., 4.5}}).value();
            for (const CommandBody& command : std::vector<CommandBody>{
                    PlayerPresence{actor, {}, false, false}, SetDayTime{10}, PlayerSneak{actor},
                    PlayerMove{actor, {1., -60., 1.}, 8, 0}, ticket(1033, {}, 0)}) {
                const auto extra = w.commands().admit(command).value();
                require(!w.apply_teleports(next_ticket) && w.pending_commands() == 2 &&
                        w.commands().cancel(extra), "no partial ownership of a mixed group");
            }
            const auto foreign = w.commands().admit(PlayerPresence{actor, {5.5, 60., 4.5}}, DimensionId::the_end).value();
            require(!w.apply_teleports(next_ticket) && w.commands().cancel(foreign), "foreign dimension deferred");
            if (!enabled) require(!w.apply_teleports(next_ticket), "local commands are off");
            require(w.commands().cancel(move) && !w.has_open_tick() && w.read_engine().dump() == original,
                    "all deferred inputs remain removable and the world is unchanged");
        }
    }
}

CIRCUIT_TEST("recovery closes a durable early relocation even if the server stopped before the tick deadline") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool restart : {false, true}) {
        auto c = player_world(id);
        c.offline = true;
        c.allow_local_commands = true;
        const auto data = server::load_server_data(c.bundle(), {}).value();
        World ordinary(c, data, World::Open::play);
        setup(ordinary);
        TemporaryWorld dir;
        c.world = dir.path;
        {
            World live(c, data, World::Open::play);
            setup(live);
            live.save(next_ticket);
            require(!dir.manifest().contains("wal19 "), "no log upgrade on a normal tick");
            for (int i = 0; i < 2; ++i) {
                const PlayerPresence relocation{actor, {3.5 + i, -60., 4.5}};
                ordinary.commands().admit(relocation).value();
                ordinary.advance();
                live.commands().admit(relocation).value();
                const auto group = live.apply_teleports(next_ticket);
                require(group && dir.manifest().contains("wal19 ") && live.has_open_tick(), "synced before the receipt");
                if (!restart || !i) live.advance();
            }
        }
        World recovered(c, data, World::Open::existing);
        require(recovered.engine().dump() == ordinary.engine().dump() &&
                recovered.commands().next_admission() == ordinary.commands().next_admission(),
                "the last relocation cannot be skipped or repeated");
    }
}
CIRCUIT_TEST("bundle frozen drops alone may open a tick and keep their identities across a cold reopen") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto memory = player_world(version);
        memory.set("player-rules", "v15");
        bundle_fixture::Bags fixture(version);
        auto data = server::load_server_data(memory.bundle(), {}).value();
        data.game = fixture.data;
        const ItemStack dirt{items::dirt, 6}, stone{items::stone, 2};
        const auto full = fixture.bag({stone, dirt});
        const auto rest = fixture.bag({stone});
        const auto seed = [&](World& world) {
            world.commands().admit(ticket(1030, {}, 0)).value();
            world.advance();
            world.commands().admit(PlayerPresence{actor, {.5, -60, .5}}).value();
            world.commands().admit(PlayerMode{actor, 0}).value();
            world.commands().admit(SetPlayerSlot{actor, 36, full}).value();
            world.advance();
        };
        const auto drop = [](World& world, int index) {
            world.commands().admit(DropItem{actor, 36, true, {.5, -58.68, .5}, {0, .1, .3}, index}).value();
        };
        World whole(memory, data, World::Open::play);
        seed(whole);
        drop(whole, 1);
        drop(whole, 0);
        whole.advance();
        for (bool finish : {false, true}) {
            TemporaryWorld dir;
            auto disk = memory;
            disk.world = dir.path;
            {
                World split(disk, data, World::Open::play);
                seed(split);
                split.save(next_ticket);
                for (int index : {1, 0}) {
                    drop(split, index);
                    const auto event = split.apply_frozen(next_ticket);
                    require(event && event->receipt.bundle_drops.size() == 1, "one new visible body");
                    const auto& entity = event->receipt.bundle_drops.front();
                    const auto current = index ? rest : ItemStack{items::bundle, 1};
                    require(event->receipt.slots == Updates{{actor, 36, current}} &&
                            entity.id.value == (index ? 1u : 2u) && entity.item().stack == (index ? dirt : stone) &&
                            !entity.item().age && entity.item().pickup_delay == 40 &&
                            split.entity_occupied({entity.uuid.high, entity.uuid.low}), "accepted slot, stack and UUID");
                    require(split.read_engine().player(actor)->slots[36] == full &&
                            !split.read_engine().entity(DimensionId::overworld, entity.id), "the baseline remains closed");
                }
                if (finish) {
                    split.advance();
                    require(split.engine().dump() == whole.engine().dump() && split.engine().events() == whole.engine().events(),
                            "one closure equals an ordinary turn");
                }
            }
            for (int reopen = 0; reopen < 2; ++reopen) {
                World restored(disk, data, World::Open::existing);
                require(!restored.has_open_tick() && restored.engine().dump() == whole.engine().dump() &&
                        restored.commands().next_admission() == whole.commands().next_admission(),
                        "cold recovery spends and drops each entry once");
            }
        }
        World deferred(memory, data, World::Open::play);
        seed(deferred);
        drop(deferred, -1);
        drop(deferred, 0);
        require(!deferred.apply_frozen(next_ticket) && !deferred.has_open_tick() &&
                deferred.pending_commands() == 2, "ordinary drops block the whole prefix");
        deferred.advance();
        auto old = player_world(version);
        auto legacy = server::load_server_data(old.bundle(), {}).value();
        World prior(old, legacy, World::Open::play);
        prior.advance(); // Consume LevelsStarted so only the unsupported drop is pending.
        drop(prior, 0);
        require(!prior.apply_frozen(next_ticket) && prior.pending_commands() == 1 && !prior.has_open_tick(),
                "v15 is required even with an explicit selected index");
    }
}

CIRCUIT_TEST("crossbow frozen prefixes recover a charged weapon and a launched arrow across a cold open") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto memory = player_world(version);
        memory.set("player-rules", "v15");
        const auto& bundle = memory.bundle();
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        const ItemStack gun{items::crossbow, 1};
        const auto seed = [&](World& world) {
            world.commands().admit(ticket(1030, {}, 0)).value();
            world.advance();
            world.commands().admit(PlayerPresence{actor, {.5, -60, .5}}).value();
            world.commands().admit(PlayerMode{actor, 0}).value();
            world.commands().admit(SetPlayerSlot{actor, 36, gun}).value();
            world.commands().admit(SetPlayerSlot{actor, 45, {items::arrow, 2}}).value();
            world.advance();
        };
        const PlayerCrossbow load{actor, 36, 25, 0, 0, 713}, fire{actor, 36, 0, 0, 0, 714};
        for (bool shoot : {false, true}) {
            World whole(memory, data, World::Open::play);
            seed(whole);
            whole.commands().admit(load).value();
            if (shoot) whole.commands().admit(fire).value();
            whole.advance();
            TemporaryWorld dir;
            auto disk = memory;
            disk.world = dir.path;
            {
                World split(disk, data, World::Open::play);
                seed(split);
                split.save(next_ticket);
                split.commands().admit(load).value();
                const auto latched = split.apply_frozen(next_ticket);
                require(latched && latched->receipt.slots.size() == 2 &&
                        latched->receipt.events.back().kind == TraceKind::crossbow_loaded &&
                        latched->receipt.crossbow_projectiles.empty(), "durable latch before simulation");
                if (shoot) {
                    split.commands().admit(fire).value();
                    const auto launched = split.apply_frozen(next_ticket);
                    require(launched && launched->receipt.crossbow_projectiles.size() == 1, "one arrow appearance");
                    const auto& arrow = launched->receipt.crossbow_projectiles.front();
                    require(arrow.id.value == 1 && arrow.arrow().shot && arrow.arrow().shot->owner == actor &&
                            split.entity_occupied({arrow.uuid.high, arrow.uuid.low}) &&
                            !split.read_engine().entity(DimensionId::overworld, arrow.id), "identity reserved in open tick");
                }
                require(split.read_engine().player(actor)->slots[36] == gun, "closed reader remains before both commands");
            }
            for (int attempt = 0; attempt != 2; ++attempt) {
                World restored(disk, data, World::Open::existing);
                require(!restored.has_open_tick() && restored.engine().dump() == whole.engine().dump() &&
                        restored.commands().next_admission() == whole.commands().next_admission(),
                        "cold recovery replays the admitted prefix once");
            }
        }
        auto old = player_world(version);
        auto legacy = server::load_server_data(old.bundle(), {}).value();
        World prior(old, legacy, World::Open::play);
        prior.advance();
        prior.commands().admit(load).value();
        require(!prior.apply_frozen(next_ticket) && prior.pending_commands() == 1 && !prior.has_open_tick(),
                "older rule sets cannot open a frozen tick through a crossbow");
    }
}

CIRCUIT_TEST("firework hand launches survive frozen recovery and never authorize a different block action") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto memory = player_world(version);
        memory.set("player-rules", "v15");
        const auto& bundle = memory.bundle();
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        constexpr BlockPos base{0, -60, 2};
        const ItemStack rockets{items::firework_rocket, 2};
        const auto seed = [&](World& world) {
            world.commands().admit(ticket(1030, {}, 0)).value();
            world.advance();
            world.commands().admit(PlayerPresence{actor, {.5, -60, .5}}).value();
            world.commands().admit(PlayerMode{actor, 0}).value();
            world.commands().admit(place(base, blocks::stone())).value();
            world.commands().admit(SetPlayerSlot{actor, 36, rockets}).value();
            world.advance();
        };
        PlayerUse launch{actor, 36, base, Direction::up, Direction::south, Direction::south, false, true, 3, 3, .5f, 1, .5f};
        launch.launch_only = true;
        World whole(memory, data, World::Open::play);
        seed(whole);
        for (int i = 0; i < 3; ++i) whole.commands().admit(launch).value();
        whole.advance();
        TemporaryWorld dir;
        auto disk = memory;
        disk.world = dir.path;
        {
            World split(disk, data, World::Open::play);
            seed(split);
            split.save(next_ticket);
            for (int i = 0; i < 3; ++i) {
                split.commands().admit(launch).value();
                const auto result = split.apply_frozen(next_ticket);
                require(result.has_value(), "launch has its own frozen command identity");
                const auto& receipt = result->receipt;
                if (i == 2) {
                    require(receipt.hand_fireworks.empty() && receipt.slots.empty() && receipt.events.size() == 1 &&
                            receipt.events.front().kind == TraceKind::command_rejected,
                            "a request based on the stale closed hand is harmless");
                    continue;
                }
                require(receipt.hand_fireworks.size() == 1 && receipt.crossbow_projectiles.empty() &&
                        receipt.slots.size() == 1 && receipt.slots.front().value.count == 1 - i,
                        "each launch debits the open hand once");
                const auto& rocket = receipt.hand_fireworks.front();
                require(rocket.id.value == static_cast<std::uint64_t>(i + 1) &&
                        rocket.rocket().projectile.count == 2 - i && !rocket.rocket().life &&
                        split.entity_occupied({rocket.uuid.high, rocket.uuid.low}) &&
                        !split.read_engine().entity(DimensionId::overworld, rocket.id),
                        "the unadvanced rocket retains its own identity and original stack");
            }
            require(split.read_engine().player(actor)->slots[36] == rockets, "closed hand stays unchanged");
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            World restored(disk, data, World::Open::existing);
            require(!restored.has_open_tick() && restored.engine().dump() == whole.engine().dump() &&
                    restored.commands().next_admission() == whole.commands().next_admission(),
                    "recovery replays both launches and the stale attempt once");
        }
        for (bool clear : {false, true}) {
            World deferred(memory, data, World::Open::play);
            seed(deferred);
            if (clear) deferred.commands().admit(SetPlayerSlot{actor, 36, {}}).value();
            auto use = launch;
            use.launch_only = clear;
            deferred.commands().admit(use).value();
            require(!deferred.apply_frozen(next_ticket) && !deferred.has_open_tick() &&
                    deferred.pending_commands() == (clear ? 2u : 1u),
                    "a normal use or earlier unrelated slot change defers the whole batch");
        }
        auto old = player_world(version);
        auto legacy = server::load_server_data(old.bundle(), {}).value();
        World prior(old, legacy, World::Open::play);
        prior.advance();
        prior.commands().admit(launch).value();
        require(!prior.apply_frozen(next_ticket) && !prior.has_open_tick(), "older rules never use the launch prefix");
    }
}

CIRCUIT_TEST("fish bucket recovery closes capture, release and stale attempts exactly once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto memory = player_world(version);
        memory.set("player-rules", "v15");
        const auto jar = official_jar(memory.bundle().protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4"
                                                                     : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(memory.bundle(), {jar, {}}).value();
        constexpr auto level = DimensionId::overworld;
        constexpr BlockPos pool{0, -59, 2};
        const auto initialize = [&](World& world) {
            world.commands().admit(ticket(1030, {}, 0)).value();
            world.advance();
            world.commands().admit(PlayerPresence{actor, {.5, -60, .5}}).value();
            world.commands().admit(PlayerMode{actor, 0}).value();
            world.commands().admit(place({0, -60, 2}, blocks::stone())).value();
            world.commands().admit(SetPlayerSlot{actor, 36, {items::cod_bucket, 1}}).value();
            world.commands().admit(SetPlayerSlot{actor, 45, {items::water_bucket, 1}}).value();
            world.advance();
        };
        const PlayerUseItem pour{actor, 36, {.5, -60 + 1.62f, .5}, 0, 21, 4.5, true, {}, true, true};
        auto next = pour;
        next.slot = 45;
        const PlayerUseAnimal take{actor, {1}, 1, true};
        const std::array<CommandBody, 5> commands{pour, pour, take, take, next};
        World whole(memory, data, World::Open::play);
        initialize(whole);
        for (const auto& command : commands) whole.commands().admit(command).value();
        whole.advance();
        require(whole.engine().block(level, pool) == blocks::water_source() &&
                !whole.engine().entity(level, {1}) && whole.engine().entity(level, {2}) &&
                whole.engine().entity(level, {2})->fish().from_bucket, "only the second release survives");
        TemporaryWorld dir;
        auto disk = memory;
        disk.world = dir.path;
        {
            World split(disk, data, World::Open::play);
            initialize(split);
            split.save(next_ticket);
            for (std::size_t i = 0; i < commands.size(); ++i) {
                split.commands().admit(commands[i]).value();
                const auto result = split.apply_frozen(next_ticket);
                require(result.has_value(), "an eligible interaction opens a durable group");
                const auto& receipt = result->receipt;
                if (i == 1 || i == 3) {
                    require(receipt.slots.empty() && receipt.fish_bucket_spawns.empty() &&
                            receipt.events.size() == 1 && receipt.events.front().kind == TraceKind::command_rejected,
                            "stale hand and stale body attempts cannot consume another item");
                    continue;
                }
                const bool capture = i == 2;
                require(receipt.slots.size() == 1 && receipt.slots.front().slot == (i == 0 ? 36 : 45) &&
                        receipt.slots.front().value.item == (capture ? items::cod_bucket : items::bucket) &&
                        receipt.fish_bucket_spawns.size() == (capture ? 0u : 1u),
                        "one hand exchange per successful command");
                if (!capture) {
                    const auto& fish = receipt.fish_bucket_spawns.front();
                    require(fish.id.value == (i == 0 ? 1u : 2u) && fish.kind == EntityKind::cod &&
                            split.entity_occupied({fish.uuid.high, fish.uuid.low}) &&
                            !split.read_engine().entity(level, fish.id), "reserved fish stays outside the closed image");
                }
            }
            require(split.read_engine().block(level, pool) == blocks::air() &&
                    split.read_engine().player(actor)->slots[36].item == items::cod_bucket,
                    "the prior completed turn stays readable until closure");
        }
        for (int pass = 0; pass < 2; ++pass) {
            World reopened(disk, data, World::Open::existing);
            require(!reopened.has_open_tick() && reopened.engine().dump() == whole.engine().dump() &&
                    reopened.commands().next_admission() == whole.commands().next_admission(),
                    "recover the same water, fish, hands, random state and next command once");
        }
        for (bool foreign : {false, true}) {
            World deferred(memory, data, World::Open::play);
            initialize(deferred);
            auto old = pour;
            old.fish_bucket = false;
            deferred.commands().admit(old).value();
            if (foreign) deferred.commands().admit(pour).value();
            require(!deferred.apply_frozen(next_ticket) && !deferred.has_open_tick() &&
                    deferred.pending_commands() == (foreign ? 2u : 1u),
                    "a legacy item use defers the entire group even before a fish bucket");
        }
    }
}

CIRCUIT_TEST("frozen player turns persist separately from a single world step and survive prefix recovery") {
    const auto speed = effects::id("speed").value();
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto memory = player_world(version);
        memory.set("player-rules", "v15");
        const auto data = server::load_server_data(memory.bundle(), {}).value();
        const auto seed = [&](World& world) {
            setup(world);
            world.commands().admit(PlayerEffect{actor, speed, 0, 401}).value();
            world.advance();
            require(world.engine().player(actor)->avatar->living.effects.at(0).levels.at(0).duration == 400,
                    "initial effect duration");
        };
        const auto submit = [](World& world) { world.commands().admit(PlayerFrozenTick{actor}).value(); };
        World whole(memory, data, World::Open::play);
        seed(whole);
        for (int i = 0; i < 12; ++i) submit(whole);
        whole.advance();
        for (bool finish : {false, true}) {
            TemporaryWorld dir;
            auto disk = memory;
            disk.world = dir.path;
            {
                World split(disk, data, World::Open::play);
                seed(split);
                split.save(next_ticket);
                for (int i = 1; i <= 12; ++i) {
                    require(split.can_tick_frozen_players(), "capacity for an independent player turn");
                    submit(split);
                    const auto group = split.apply_frozen(next_ticket);
                    require(group && group->receipt.frozen_players.at(actor).avatar->living.effects.at(0).levels.at(0).duration == 400 - i &&
                            split.engine().time() == 3 && split.read_engine().time() == 3 &&
                            split.read_engine().player(actor)->avatar->living.effects.at(0).levels.at(0).duration == 400,
                            "the live receipt advances but the last closed tick remains immutable");
                }
                if (finish) {
                    split.advance();
                    require(split.engine().dump() == whole.engine().dump() && split.engine().events() == whole.engine().events(),
                            "same player and cow state on ordinary closure");
                }
            }
            for (int count = 0; count < 2; ++count) {
                World restored(disk, data, World::Open::existing);
                require(!restored.has_open_tick() && restored.engine().dump() == whole.engine().dump() &&
                        restored.commands().next_admission() == whole.commands().next_admission(),
                        "a crash or clean closure charges each turn exactly once");
            }
        }
        World fenced(memory, data, World::Open::play);
        seed(fenced);
        fenced.commands().admit(PlayerFrozenTick{actor}).value();
        fenced.commands().admit(WorldBorderChange{250}).value();
        require(fenced.can_tick_frozen_players() && fenced.apply_frozen(next_ticket), "a moving border does not halt the players");
        World blocked(memory, data, World::Open::play);
        seed(blocked);
        blocked.commands().admit(SetGameRule{"naturalRegeneration", 0}).value();
        require(!blocked.can_tick_frozen_players() && !blocked.apply_frozen(next_ticket) &&
                !blocked.can_tick_frozen_players() && blocked.pending_commands() == 1,
                "no artificial turn behind a deferred input");
        blocked.advance();
        require(blocked.can_tick_frozen_players() &&
                blocked.engine().player(actor)->avatar->living.effects.at(0).levels.at(0).duration == 399,
                "only the real advance ran");
    }
}
} // namespace
