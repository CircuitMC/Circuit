// SPDX-License-Identifier: AGPL-3.0-only
// A fault in each kind of unit: what a restart removes, what it keeps, and
// what it refuses. The program is linked with
// --wrap=circuit_unit_started, so every unit asks the test first.
#include "../../../app/fault_repair.hpp"
#include "../../../app/world.hpp"
#include "../../support/check.hpp"
#include "../../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <unistd.h>
#include <utility>

namespace {
// Returns whether the unit that starts now has the fault.
std::function<bool(const circuit::runtime::FaultUnit&)> faulty;
} // namespace

extern "C" void __wrap_circuit_unit_started(const circuit::runtime::FaultUnit& unit) {
    if (faulty && faulty(unit)) throw std::runtime_error("injected");
}

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
using runtime::FaultUnit;
namespace unit = runtime::unit;
constexpr auto level = DimensionId::overworld;
constexpr BlockPos chest_at{8, 1, 8}, glass_at{5, 1, 4};

struct Inject {
    explicit Inject(std::function<bool(const FaultUnit&)> which) { faulty = std::move(which); }
    ~Inject() { faulty = nullptr; }
};

struct Temp {
    std::filesystem::path path;
    Temp() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-fault-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary world");
        path = name;
    }
    ~Temp() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

app::Config config_for(const char* version, const std::filesystem::path& path) {
    auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=20\ngame-rule.spawnChunkRadius=0\n");
    c.version = version;
    c.world = path;
    c.set("entity-namespace", "63f9ab5a-38ea-4024-b27d-e4754881f540");
    c.set("player-rules", "v15");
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

// The only kept file with this ending; empty if there is none.
std::string rejected(const std::filesystem::path& world, std::string_view ending) {
    std::string found;
    for (auto& [name, text] : files_of(world)) {
        if (!name.starts_with("rejected-") || !name.ends_with(ending)) continue;
        require(found.empty(), "one input was set aside");
        found = std::move(text);
    }
    return found;
}

std::string startup_error(const app::Config& c, const server::ServerData& data) {
    try {
        World w(c, data, World::Open::play);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

unsigned items_in(const WorldDump& state) {
    unsigned count = 0;
    for (const auto& l : state.levels) {
        for (const auto& e : l.entities) count += e.saved_stack().count;
        for (const auto& [pos, be] : l.block_entities)
            for (const auto& s : be.slots) count += s.count;
    }
    return count;
}

bool has_block(const WorldDump& state, BlockPos pos) {
    return std::ranges::contains(state.overworld().blocks, pos, [](const auto& entry) { return entry.first; });
}

// A chest with 12 items and two loose stacks of 5 and 7, in a column that
// stays loaded across restarts.
void furnish(World& w) {
    w.commands().admit(AddTicket{1000, {}, 0, TicketType::forced}).value();
    w.advance();
    w.commands().admit(place(chest_at, blocks::chest())).value();
    w.advance();
    w.commands().admit(insert(chest_at, 0, items::diamond, 9)).value();
    w.commands().admit(insert(chest_at, 13, items::iron_ingot, 3)).value();
    w.commands().admit(SpawnItem{{2.5, 1, 2.5}, {}, {items::stone, 5}, 40}).value();
    w.commands().admit(SpawnItem{{12.5, 1, 12.5}, {}, {items::redstone, 7}, 40}).value();
    w.advance();
    w.advance();
    require(items_in(w.engine().dump()) == 24, "the items of the test world");
}

// Logs the input and ends with the injected fault. Returns its description.
std::string fail(World& w) {
    try {
        w.advance();
    } catch (const std::runtime_error& e) {
        require(std::string_view(e.what()) == "injected" && w.fault().has_value(), "the engine names its unit");
        return *w.fault();
    }
    require(false, "the tick fails");
    return {};
}

// The state before the repair is on disk in full, and the new history
// replays to the same world.
void check_history(const app::Config& c, World& w, const WorldDump& good) {
    const auto bytes = rejected(c.world, ".bin");
    const auto kept = storage::decode_checkpoint(std::as_bytes(std::span(bytes)));
    require(kept.has_value() && kept->state == good, "the state before the repair can be read back");
    w.commands().admit(place({6, 1, 4}, blocks::glass())).value();
    for (int i = 0; i < 5; ++i) w.advance();
}
void check_replay(const app::Config& c, const server::ServerData& data, const WorldDump& last) {
    World reader(c, data, World::Open::existing);
    require(reader.engine().dump() == last, "the log replays to the same world");
}

template <class Body> void on_both(Body body) {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        const auto c = config_for(version, directory.path);
        const auto data = server::load_server_data(c.bundle(), {}).value();
        body(c, data);
    }
}

CIRCUIT_TEST("a restart removes the one entity whose turn fails") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        WorldDump good, last;
        std::string text;
        {
            World w(c, data, World::Open::play);
            furnish(w);
            good = w.engine().dump();
            const auto& entities = good.overworld().entities;
            const auto it = std::ranges::find_if(entities, [](const Entity& e) { return e.saved_stack().item == items::stone; });
            require(it != entities.end(), "the stack of stone");
            const auto who = it->uuid;
            text = who.text();
            faulty = [who, from = good.time](const FaultUnit& u) {
                const auto* e = std::get_if<unit::Entity>(&u.work);
                return e && e->uuid == who && u.tick > from;
            };
            w.commands().admit(place(glass_at, blocks::glass())).value();
            const auto fault = fail(w);
            require(fault.contains(text) && fault.contains(std::format("tick {}", good.time + 1)), "the live report: " + fault);
        }
        const Inject bug(faulty);
        auto stop = c;
        stop.set("on-fault", "stop");
        const auto before = files_of(c.world);
        require(startup_error(stop, data).contains("on-fault") && files_of(c.world) == before, "stop leaves the world alone");
        {
            World w(c, data, World::Open::play);
            const auto state = w.engine().dump();
            require(state.time == good.time + 1 && has_block(state, glass_at), "the input ran after the repair");
            require(items_in(state) == 19 && state.overworld().entities.size() == good.overworld().entities.size() - 1,
                    "one stack of 5 is gone and nothing else");
            const auto report = rejected(c.world, ".txt");
            require(report.contains(text) && report.contains("5 minecraft:stone") && report.contains("in overworld"), report);
            check_history(c, w, good);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a restart empties the one block entity whose turn fails and lists its stacks") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        WorldDump good, last;
        // The hook cannot see the content that is at fault. The turn fails
        // while it is there: live, in two replays and without input.
        int failures = 4;
        const Inject bug([&](const FaultUnit& u) {
            const auto* b = std::get_if<unit::BlockEntity>(&u.work);
            return b && b->pos == chest_at && good.time && u.tick == good.time + 1 && failures-- > 0;
        });
        {
            World w(c, data, World::Open::play);
            furnish(w);
            good = w.engine().dump();
            w.commands().admit(place(glass_at, blocks::glass())).value();
            require(fail(w).contains("8 1 8 in overworld"), "the live report names the position");
        }
        {
            World w(c, data, World::Open::play);
            const auto state = w.engine().dump();
            require(items_in(state) == 12 && has_block(state, chest_at) && has_block(state, glass_at), "the chest stands and is empty");
            const auto report = rejected(c.world, ".txt");
            for (const auto* part : {"minecraft:chest", "8 1 8 in overworld", "slot 0: 9 minecraft:diamond", "slot 13: 3 minecraft:iron_ingot"})
                require(report.contains(part), std::format("expected \"{}\": {}", part, report));
            check_history(c, w, good);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a restart removes the one scheduled tick that fails") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        constexpr BlockPos button_at{4, 1, 4};
        const Inject bug([&](const FaultUnit& u) {
            const auto* t = std::get_if<unit::ScheduledTick>(&u.work);
            return t && t->tick.pos == button_at;
        });
        WorldDump good, last;
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.commands().admit(place(button_at, blocks::button(blocks::ButtonKind::stone, false, Direction::west, blocks::LeverFace::floor))).value();
            w.commands().admit(use_block(button_at)).value();
            w.advance();
            good = w.engine().dump();
            require(good.overworld().ticks.size() == 1, "the button waits for its release");
            while (good.overworld().ticks.front().tick.due > good.time + 1) {
                w.advance();
                good = w.engine().dump();
            }
            fail(w);
        }
        {
            World w(c, data, World::Open::play);
            const auto state = w.engine().dump();
            require(state.time == good.time + 1 && state.overworld().ticks.empty() && has_block(state, button_at), "only the tick is gone");
            require(items_in(state) == 24, "no item is lost");
            require(rejected(c.world, ".txt").contains("4 1 4 in overworld"), "the report names the position");
            check_history(c, w, good);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a restart drops the connection of a player whose turn fails and removes nothing") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        constexpr PlayerKey alex{4, 2};
        WorldDump good, last;
        const Inject bug([&](const FaultUnit& u) {
            const auto* p = std::get_if<unit::Player>(&u.work);
            return p && p->key == alex && good.time && u.tick > good.time;
        });
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.commands().admit(PlayerPresence{alex, {4.5, 1., 9.5}}).value();
            w.advance();
            good = w.engine().dump();
            require(good.players.size() == 1, "the player is saved");
            require(fail(w).contains(entity::Uuid{alex.hi, alex.lo}.text()), "the live report names the player");
        }
        {
            World w(c, data, World::Open::play);
            require(w.engine().dump() == good, "the last good tick, unchanged");
            require(!rejected(c.world, ".txt").contains("Repair"), "nothing was removed");
            check_history(c, w, good);
            last = w.engine().dump();
            require(items_in(last) == 24 && last.players == good.players && last.overworld().presences.empty(), "the player is saved but not there");
        }
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a restart removes nothing when the engine cannot name a stored unit") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        std::function<bool(const FaultUnit&)> bug;
        {
            World w(c, data, World::Open::play);
            furnish(w);
            bug = [from = w.engine().time()](const FaultUnit& u) { return std::holds_alternative<unit::LevelStage>(u.work) && u.tick > from; };
            faulty = bug;
            fail(w);
        }
        const Inject still(bug);
        const auto before = files_of(c.world);
        const auto error = startup_error(c, data);
        require(error.contains("even without input") && error.contains("Nothing was removed"), error);
        require(files_of(c.world) == before, "a refusal changes no file");
    });
}

CIRCUIT_TEST("a fault under the commands of a restart is repaired before the world opens") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        // The chest fails only in ticks with commands: live, in two replays
        // and in the rehearsal of the first tick after the restart.
        int failures = 1000;
        std::uint64_t at = 0;
        bool commands = false;
        const Inject bug([&](const FaultUnit& u) {
            if (u.tick != at) return false;
            if (std::holds_alternative<unit::Command>(u.work)) commands = true;
            const auto* b = std::get_if<unit::BlockEntity>(&u.work);
            return b && b->pos == chest_at && std::exchange(commands, false) && failures-- > 0;
        });
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.commands().admit(place(glass_at, blocks::glass())).value();
            at = w.engine().time() + 1;
            fail(w);
        }
        const auto before = files_of(c.world);
        const auto error = startup_error(c, data);
        require(error.contains("after a restart") && files_of(c.world) == before, "no restart may pile up files: " + error);
        failures = 3;
        World w(c, data, World::Open::play);
        require(items_in(w.engine().dump()) == 12 && !has_block(w.engine().dump(), glass_at), "input withdrawn, chest emptied");
        w.advance();
        require(rejected(c.world, ".txt").contains("Repair: emptied the block entity"), "one report");
    });
}

CIRCUIT_TEST("a repair takes exactly the named unit out of a state") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        World w(c, data, World::Open::play);
        furnish(w);
        const auto good = w.engine().dump();
        const auto& bundle = c.bundle();
        const BlockEvent event{{4, 1, 4}, BlockType::note_block, 0, 0};
        auto state = good;
        const auto refused = [&](unit::Entity who) {
            require(!app::faults::remove(state, {level, who}, bundle) && state == good, "a unit that is not in the state");
        };
        refused({EntityId{999999}, {}, EntityKind::item});
        refused({good.overworld().entities.front().id, {1, 2}, EntityKind::item});
        require(!app::faults::remove(state, {level, unit::BlockEvent{event}}, bundle) && state == good, "an event of the failed tick");
        require(!app::faults::remove(state, {}, bundle) && state == good, "no unit");

        const FunctionSchedule::Entry first{good.day_time + 100, false, "test:one"}, second{good.day_time + 100, true, "test:one"};
        auto& overworld = *std::ranges::find(state.levels, level, &LevelDump::dimension);
        overworld.block_events.push_back(event);
        require(state.schedule.add(first, true) && state.schedule.add(second, true), "two functions");
        require(app::faults::remove(state, {level, unit::ScheduledFunction{first.id, first.tag, first.due}}, bundle).has_value() &&
                    state.schedule.entries() == std::vector{second}, "the other function stays");
        require(app::faults::remove(state, {level, unit::BlockEvent{event}}, bundle).has_value(), "a stored event");
        state.schedule = good.schedule;
        require(state == good, "and nothing else");
    });
}

CIRCUIT_TEST("a restart that removes the passenger in front moves the one behind up") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        constexpr Vec3 berth{12.5, 1., 4.5};
        const auto boat = [](const WorldDump& state) -> const Entity& {
            const auto it = std::ranges::find(state.overworld().entities, EntityKind::boat, &Entity::kind);
            require(it != state.overworld().entities.end(), "the boat is there");
            return *it;
        };
        const auto seats = [&](const WorldDump& state) { return boat(state).vehicle_ride().read().seats; };
        WorldDump good, last;
        Inject bug(nullptr);
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.commands().admit(SummonEntity{"minecraft:oak_boat", berth, {}}).value();
            w.commands().admit(SpawnAnimal{.species = AnimalSpecies::pig, .position = berth}).value();
            w.advance();
            for (int i = 0; i < 20 && !seats(good = w.engine().dump())[0].occupied(); ++i) w.advance();
            require(seats(good)[0].creature.value != 0, "a pig in front");
            w.commands().admit(SpawnAnimal{.species = AnimalSpecies::pig, .position = berth}).value();
            for (int i = 0; i < 20 && !seats(good = w.engine().dump())[1].occupied(); ++i) w.advance();
            require(seats(good)[1].occupied(), "somebody behind it");
            const auto front = std::ranges::find(good.overworld().entities, seats(good)[0].creature, &Entity::id)->uuid;
            faulty = [front, from = good.time](const FaultUnit& u) {
                const auto* e = std::get_if<unit::Entity>(&u.work);
                return e && e->uuid == front && u.tick > from;
            };
            w.commands().admit(place(glass_at, blocks::glass())).value();
            fail(w);
        }
        {
            World w(c, data, World::Open::play);
            const auto state = w.engine().dump();
            require(state.time == good.time + 1 && has_block(state, glass_at), "the input ran after the repair");
            require(state.overworld().entities.size() == good.overworld().entities.size() - 1, "only the pig in front is gone");
            const auto now = seats(state), then = seats(good);
            require(now[0] == then[1] && !now[1].occupied(), "the seat in front is taken again");
            require(rejected(c.world, ".txt").contains("released from its seat"), "the report names the seat");
            check_history(c, w, good);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
    });
}

// Only the second of three committed prefixes leads to the fault.
CIRCUIT_TEST("a restart keeps every prefix of a frozen tick in front of the one that fails") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        WorldDump good, last;
        bool armed = false;
        std::uint64_t bad{};
        Inject bug([&](const FaultUnit& u) {
            if (const auto* command = std::get_if<unit::Command>(&u.work)) {
                // Another engine starts with the first command of the tick.
                if (command->admission < bad) armed = false;
                if (command->admission == bad) armed = true;
            }
            return std::holds_alternative<unit::LevelStage>(u.work) && std::exchange(armed, false);
        });
        const auto create = [](std::string name) { return ScoreMutation{ScoreMutation::Create{name, name}}; };
        {
            World w(c, data, World::Open::play);
            furnish(w);
            good = w.engine().dump();
            for (const auto* name : {"first", "second", "third"}) {
                const auto at = w.commands().admit(create(name)).value();
                if (name == std::string_view("second")) bad = at;
                require(w.apply_frozen(w.next_ticket()).has_value(), "a prefix of its own");
            }
            fail(w);
        }
        {
            World w(c, data, World::Open::play);
            const auto state = w.engine().dump();
            require(state.time == good.time + 1, "the tick is closed");
            require(state.scores.image().objectives.size() == 1 && state.scores.image().objectives[0].name == "first",
                    "what came before the cause stays");
            require(rejected(c.world, ".txt").contains("Withdrawn: 2 of its 3 commands"), "the report counts the others");
            check_history(c, w, good);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a checkpoint whose state the engine refuses gives way to the previous one") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        constexpr BlockPos button_at{4, 1, 4};
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.commands().admit(place(button_at, blocks::button(blocks::ButtonKind::stone, false, Direction::west, blocks::LeverFace::floor))).value();
            w.commands().admit(use_block(button_at)).value();
            w.advance();
            w.save(1100, World::SavePoint::shutdown);
        }
        WorldDump good;
        {
            // The file can be read, but holds the same scheduled tick twice.
            storage::PosixFilesystem fs;
            storage::WorldDirectory dir(fs, c.world, c.version, std::string(c.bundle().rules->id), c.entity_namespace);
            auto r = dir.recover().value().value();
            good = r.checkpoint.state;
            auto& edited = *std::ranges::find(r.checkpoint.state.levels, level, &LevelDump::dimension);
            require(edited.ticks.size() == 1, "the button waits for its release");
            edited.ticks.push_back(edited.ticks.front());
            edited.ticks.back().tick.suborder = edited.next_suborder++;
            dir.checkpoint_columns(r.checkpoint).value();
        }
        const auto before = files_of(c.world);
        require(startup_error(c, data).contains("is refused") && files_of(c.world) == before, "the constructor reports it");
        {
            const auto reader = World::open(c, World::Open::existing, &data);
            require(reader.read_engine().dump() == good && files_of(c.world) == before, "a reader sees the previous checkpoint");
        }
        {
            auto w = World::open(c, World::Open::play, &data);
            require(w.engine().dump() == good, "the previous checkpoint");
            for (int i = 0; i < 30; ++i) w.advance();
            good = w.engine().dump();
        }
        require(std::ranges::any_of(files_of(c.world), [](const auto& f) { return f.first.starts_with("damaged-gen-"); }), "the refused file is kept");
        check_replay(c, data, good);
    });
}

CIRCUIT_TEST("saves that no start accepts leave the last good one in place, twice in a row and more") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        WorldDump last;
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.save(1100);
            w.finish_check();
            require(w.checked() && w.checked()->trusted && w.checked()->tick == w.engine().time(), "a good save");
            const auto good = w.checked()->name;
            for (int i = 0; i < 3; ++i) {
                w.commands().admit(place({6 + i, 1, 4}, blocks::glass())).value();
                for (int k = 0; k < 5; ++k) w.advance();
                w.save(1); // the number belongs to the start area: every start refuses it
                w.finish_check();
                require(w.checked()->refused && !w.checked()->trusted && w.checked()->tick == w.engine().time() &&
                        w.checked()->fallback < w.checked()->name && files_of(c.world).contains(w.checked()->fallback) &&
                        files_of(c.world).contains(good), "refused: " + w.checked()->reason);
            }
            w.advance();
            last = w.engine().dump();
        }
        const auto before = files_of(c.world);
        require(!startup_error(c, data).empty() && files_of(c.world) == before, "the newest save does not open");
        {
            const auto reader = World::open(c, World::Open::existing, &data);
            require(reader.read_engine().dump() == last && files_of(c.world) == before, "the good one and the log lead to the last tick");
        }
        {
            auto w = World::open(c, World::Open::play, &data);
            require(w.engine().dump() == last && has_block(last, {8, 1, 4}), "nothing is lost");
            for (int i = 0; i < 5; ++i) w.advance();
            w.save(1100, World::SavePoint::shutdown);
            last = w.engine().dump();
        }
        check_replay(c, data, last);
        require(startup_error(c, data).empty(), "opens as usual again");
    });
}

CIRCUIT_TEST("without memory for a second world saves keep the last good one and a repaired world still starts") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        struct Room {
            explicit Room(bool answer) { World::room_for_check = [answer] { return answer; }; }
            ~Room() { World::room_for_check = nullptr; }
        };
        WorldDump last;
        {
            World w(c, data, World::Open::play);
            furnish(w);
            w.save(1100);
            w.finish_check();
            const auto good = w.checked()->name;
            {
                const Room none(false);
                for (int i = 0; i < 3; ++i) {
                    w.advance();
                    w.save(1100);
                    w.finish_check();
                    require(!w.checked()->trusted && !w.checked()->refused && files_of(c.world).contains(good), "not proven: " + w.checked()->reason);
                }
            }
            require(startup_error(c, data).contains("use"), "one owner");
            w.advance();
            w.save(1100);
            w.finish_check();
            const auto files = files_of(c.world);
            require(w.checked()->trusted, "checked again later");
            require(files.contains(good) && files.contains(w.checked()->name) &&
                        std::ranges::count_if(files, [](const auto& f) { return f.first.starts_with("gen-"); }) == 2,
                    "and both are kept, without those between them");
            // The next start has to withdraw this input.
            const Inject bug([from = w.engine().time()](const FaultUnit& u) {
                const auto* b = std::get_if<unit::BlockEntity>(&u.work);
                return b && b->pos == chest_at && u.tick > from;
            });
            (void)fail(w);
        }
        {
            const Room none(false);
            int failures = 3; // in two replays and without input
            const Inject bug([&](const FaultUnit& u) {
                const auto* b = std::get_if<unit::BlockEntity>(&u.work);
                return b && b->pos == chest_at && failures-- > 0;
            });
            World w(c, data, World::Open::play);
            require(!rejected(c.world, ".txt").empty(), "one input was withdrawn");
            for (int i = 0; i < 5; ++i) w.advance();
            last = w.engine().dump();
        }
        check_replay(c, data, last);
        // Neither generation leads back to the withdrawn input.
        std::string newest;
        for (const auto& [name, bytes] : files_of(c.world)) if (name.starts_with("gen-")) newest = std::max(newest, name);
        std::filesystem::resize_file(c.world / newest, 20);
        check_replay(c, data, last);
    });
}

CIRCUIT_TEST("a world that ends while its save is checked opens from either save") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        for (const bool stopped : {true, false}) {
            WorldDump last;
            {
                auto w = World::open(c, World::Open::play, &data);
                if (stopped) furnish(w);
                w.save(1100);
                w.advance();
                w.save(1101, stopped ? World::SavePoint::shutdown : World::SavePoint::checkpoint);
                last = w.engine().dump();
            }
            check_replay(c, data, last);
            std::string newest;
            for (const auto& [name, bytes] : files_of(c.world))
                if (name.starts_with("gen-")) newest = std::max(newest, name);
            std::ofstream(c.world / newest, std::ios::binary | std::ios::trunc) << "damaged";
            check_replay(c, data, last);
        }
    });
}

CIRCUIT_TEST("a saved ride that only the player or only the boat knows of ends when the world opens") {
    on_both([](const app::Config& c, const server::ServerData& data) {
        constexpr PlayerKey alex{4, 2};
        for (const bool boat_knows : {false, true}) {
            auto config = c;
            config.world /= boat_knows ? "boat" : "player";
            {
                World w(config, data, World::Open::play);
                furnish(w);
                w.commands().admit(SummonEntity{"minecraft:oak_boat", {12.5, 1., 4.5}, {}}).value();
                w.commands().admit(PlayerPresence{alex, {12.5, 1., 6.5}}).value();
                w.advance();
                const auto state = w.engine().dump();
                const auto hull = std::ranges::find(state.overworld().entities, EntityKind::boat, &Entity::kind);
                w.commands().admit(PlayerBoat{alex, hull->id, PlayerBoat::Action::board}).value();
                w.advance();
                require(w.engine().player(alex)->avatar->vehicle.value != 0, "aboard");
                w.save(1100, World::SavePoint::checkpoint);
            }
            Tick at{};
            {
                storage::PosixFilesystem fs;
                storage::WorldDirectory dir(fs, config.world, config.version, std::string(config.bundle().rules->id), config.entity_namespace);
                auto r = dir.recover().value().value();
                auto& state = r.checkpoint.state;
                at = state.time;
                const auto player = std::ranges::find(state.players, alex, &PlayerInventory::player);
                auto& bodies = std::ranges::find(state.levels, level, &LevelDump::dimension)->entities;
                const auto hull = std::ranges::find(bodies, EntityKind::boat, &Entity::kind);
                require(player != state.players.end() && player->avatar->vehicle == hull->id, "the ride is saved");
                if (boat_knows) player->avatar->vehicle = {};
                else hull->vehicle_ride().edit().vacate(0);
                dir.checkpoint_columns(r.checkpoint).value();
            }
            WorldDump state;
            {
                auto w = World::open(config, World::Open::play, &data);
                state = w.engine().dump();
                require(state.time == at && !w.engine().player(alex)->avatar->vehicle.value &&
                        !std::ranges::find(state.overworld().entities, EntityKind::boat, &Entity::kind)->vehicle_ride().read().seats[0].occupied(),
                        "the latest state, without the ride");
                for (int i = 0; i < 5; ++i) w.advance();
                state = w.engine().dump();
                w.save(1200, World::SavePoint::shutdown);
            }
            check_replay(config, data, state);
        }
    });
}
} // namespace
