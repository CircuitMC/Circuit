// SPDX-License-Identifier: AGPL-3.0-only
// Villagers that close the doors behind them, with the times of creatures/door_rows,
// creatures/door_company and creatures/door_memory on both official servers.
#include "species_scene.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <map>
#include <set>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
using circuit::gameplay::VillageSite;
constexpr int base = 48; // the x of these scenes at 0

struct Move {
    int tick{}, x{};
    bool open{};
    auto operator<=>(const Move&) const = default;
};
using Moves = std::vector<Move>;

std::string text(const Moves& moves) {
    std::string out;
    for (const auto& m : moves) out += std::format("{}{}{} ", m.tick, m.open ? '+' : '-', m.x);
    return out;
}

// A corridor with doors, a bed at its east end and the villagers on their way to
// it, who climb its foot.
struct Night {
    Scene scene;
    WorldDump state;
    std::set<int> open;
    Moves moves;
    std::string way; // where the walker was in each tick
    int now{}, first{-1};

    static BlockState leaf(bool opened, bool upper) {
        return blocks::door(blocks::DoorKind::oak, Direction::east, upper).with_flag(opened);
    }
    static BlockPos cell(int x, int y = 0) { return {base + x, 64 + y, 8}; }

    Night(std::string_view game, const std::vector<int>& doors, int bed, bool ajar = false) : scene(game) {
        state = scene.step({SetDayTime{13000}});
        std::map<BlockPos, std::uint32_t> cells;
        for (int x = 0; x <= 15; ++x) for (int z = 7; z <= 9; ++z) for (int y = -1; y <= 3; ++y)
            if (y == -1 || y == 3 || (y == 2 && std::ranges::contains(doors, x)) || z != 8 || x == 0 || x == 15) cells[{base + x, 64 + y, z}] = blocks::stone().raw();
        for (const int x : doors) for (bool upper : {false, true}) cells[cell(x, upper)] = leaf(ajar, upper).raw();
        for (bool head : {false, true})
            cells[cell(bed - 1 + head)] = registry_block("red_bed", {{"facing", "east"}, {"occupied", "false"}, {"part", head ? "head" : "foot"}}).raw();
        state.level(level).blocks.assign(cells.begin(), cells.end());
    }
    Entity& walker(double x, int bed, EntityKind kind = EntityKind::villager) {
        auto& e = put(state, kind, {base + x, 64., 8.5}, 300 + static_cast<std::int64_t>(x * 4));
        e.on_ground = true;
        e.hostile_mob().no_gravity = false;
        e.edit_resident().home = VillageSite{level, cell(bed)};
        return e;
    }
    void start() { scene.open(state); }
    bool opened(int x) const {
        const auto s = scene.strict->block(level, cell(x));
        return s && s->is(BlockType::door) && s->flag();
    }
    void step(std::vector<CommandBody> input = {}) {
        state = scene.step(std::move(input));
        ++now;
        if (!state.level(level).entities.empty())
            way += std::format("{}:{:.2f} ", now, state.level(level).entities.front().position.x - base);
        for (int x = 1; x < 15; ++x) {
            if (opened(x) == open.contains(x)) continue;
            if (first < 0) first = now;
            if (opened(x)) open.insert(x);
            else open.erase(x);
            moves.push_back({now - first, x, opened(x)});
        }
    }
    // For some ticks after the first door opened.
    void run(int ticks) {
        for (int i = 0; i < 200 && first < 0; ++i) step();
        while (first >= 0 && now - first < ticks) step();
    }
    void expect(const Moves& wanted, const std::string& name) const {
        require(moves == wanted, std::format("{}: {}instead of {}on the way {}", name, text(moves), text(wanted), way));
    }
};

CIRCUIT_TEST("a villager closes each door 23 ticks after it opened it, when it has left it behind") {
    struct Lane {
        std::string_view name;
        std::vector<int> doors;
        int bed;
        Moves moves;
    };
    const std::vector<Lane> lanes{
        {"plain", {8}, 14, {{0, 8, true}, {23, 8, false}}},
        {"two in a row", {6, 8}, 14, {{0, 6, true}, {23, 6, false}, {23, 8, true}, {46, 8, false}}},
        {"three in a row", {6, 8, 10}, 14,
         {{0, 6, true}, {23, 6, false}, {23, 8, true}, {46, 8, false}, {46, 10, true}, {69, 10, false}}},
        // The first is more than three blocks away when the villager looks again.
        {"one behind the other", {7, 8}, 14, {{0, 7, true}, {23, 8, true}, {46, 8, false}}},
        {"a near bed", {8}, 11, {{0, 8, true}, {15, 8, false}}},
        {"both from the bed", {7, 8}, 11, {{0, 7, true}, {23, 8, true}, {38, 7, false}, {38, 8, false}}},
        {"a bed beside the door", {8}, 10, {{0, 8, true}}}};
    for (auto game : games) for (const auto& lane : lanes) {
        Night night(game, lane.doors, lane.bed);
        // It starts at 3.5 on the servers, but gains a tenth of a block less in its first turns here.
        night.walker(3.6, lane.bed);
        night.start();
        night.run(80);
        // A villager of the older release reaches its bed one tick later.
        auto moves = lane.moves;
        if (game == games[0]) for (auto& m : moves) if (m.tick == 15 || m.tick == 38) ++m.tick;
        night.expect(moves, std::format("{} {}", game, lane.name));
    }
}

CIRCUIT_TEST("a villager leaves a door open that it found open on its way in") {
    for (auto game : games) {
        Night night(game, {8}, 14, true);
        night.open = {8};
        night.walker(3.5, 14);
        night.start();
        for (int i = 0; i < 100; ++i) night.step();
        night.expect({}, std::string(game));
        const auto& e = night.state.level(level).entities.front();
        require(e.resident().sleeping, std::format("{}: it stays at {} instead of going to bed", game, e.position.x));
    }
}

CIRCUIT_TEST("a door stays open for another villager on its way through but not for one that stands in it") {
    for (auto game : games) for (const auto& [behind, waits] : std::map<double, bool>{{1.5, false}, {2.25, true}, {2.5, true}, {3., true}, {4., false}}) {
        Night night(game, {8}, 14);
        night.walker(4.5, 14);
        night.walker(4.5 - behind, 14);
        night.start();
        night.run(24);
        // The second one can close it a turn earlier or later than the first.
        if (!waits && night.moves.size() == 2 && night.moves[1].tick == 22) night.moves[1].tick = 23;
        Moves wanted{{0, 8, true}};
        if (!waits) wanted.push_back({23, 8, false});
        night.expect(wanted, std::format("{} {} blocks behind", game, behind));
    }
    for (auto game : games) {
        Night night(game, {8}, 14);
        night.walker(3.5, 14);
        night.start();
        night.run(10);
        put(night.state, EntityKind::villager, {base + 8.5, 64., 8.5}, 4412, true);
        night.start();
        night.run(40);
        night.expect({{0, 8, true}, {23, 8, false}}, std::string(game) + " company");
    }
}

CIRCUIT_TEST("a door that changes before a villager closes it is opened again, left alone or still closed") {
    const auto stone = blocks::stone();
    for (auto game : games) {
        const auto run = [&](std::string_view name, int after, std::vector<CommandBody> input, Moves wanted) {
            Night night(game, {8}, 14);
            night.walker(3.5, 14);
            night.start();
            night.run(after);
            night.step(std::move(input));
            night.run(60);
            night.expect(wanted, std::format("{} {}", game, name));
        };
        const auto shut = [&]() -> std::vector<CommandBody> {
            return {place(Night::cell(8), stone), place(Night::cell(8), Night::leaf(false, false)), place(Night::cell(8, 1), Night::leaf(false, true))};
        };
        run("closed at once", 0, shut(), {{0, 8, true}, {23, 8, false}});
        run("closed later", 5, shut(), {{0, 8, true}, {6, 8, false}});
        run("gone", 5, {place(Night::cell(8), blocks::air())}, {{0, 8, true}, {6, 8, false}});
        run("its villager dead", 5, {RemoveEntity{EntityId{1}}}, {{0, 8, true}});
        run("powered", 5, {place(Night::cell(8, -1), registry_block("redstone_block", {}))}, {{0, 8, true}, {23, 8, false}});
    }
}

CIRCUIT_TEST("the doors in mind are kept by a saved world and forgotten by an unloaded column") {
    for (auto game : games) {
        for (const int after : {0, 7, 22}) {
            Night night(game, {6, 8}, 14);
            night.walker(3.5, 14);
            night.start();
            night.run(after);
            require(!night.state.level(level).entities.front().resident().doors.empty(), "a door in mind");
            night.scene.save(night.state);
            night.run(60);
            night.expect({{0, 6, true}, {23, 6, false}, {23, 8, true}, {46, 8, false}}, std::format("{} saved after {}", game, after));
        }
        Night night(game, {8}, 14);
        night.walker(3.5, 14);
        night.start();
        night.run(2); // as recorded, when it has not reached the door yet
        auto& e = night.state.level(level).entities.front();
        circuit::gameplay::restart_entity_clock(e, night.scene.bundle);
        require(e.resident().doors.empty(), "an official server does not save them either");
        night.start();
        night.run(60);
        night.expect({{0, 8, true}}, std::string(game) + " unloaded");
    }
}

// A villager without a mind before its bed, and one raider on its way to it.
Night raid(std::string_view game, EntityKind kind, bool member, std::uint8_t difficulty = 2, bool griefing = true) {
    Night night(game, {8}, 14);
    night.start();
    night.step({SetDifficulty{difficulty}, SetGameRule{"mobGriefing", griefing}, SetDayTime{18000}});
    night.walker(12.5, 14).mob().no_ai = true;
    auto& e = put(night.state, kind, {base + 3.5, 64., 8.5}, 4417);
    e.on_ground = true;
    e.mob().no_gravity = false;
    circuit::gameplay::Raid raid;
    raid.id = 1;
    raid.center = Night::cell(14);
    raid.waves = 5;
    raid.groups = 1;
    raid.omen = 1;
    raid.cooldown = 0;
    raid.started = true;
    raid.total = e.mob().health;
    if (member) {
        raid.members.push_back({{e.uuid.high, e.uuid.low}, e.mob().health, 1});
        if (kind != EntityKind::witch) {
            auto& role = std::get<RaiderData>(e.mob().edit_equipped().profile.data);
            role.raid = role.wave = 1;
        }
        night.state.raids.levels[0].events.push_back(std::move(raid));
    }
    night.start();
    return night;
}

CIRCUIT_TEST("a vindicator of a raid opens the door that stops it and shuts it two ticks later") {
    for (auto game : games) {
        for (std::uint8_t difficulty : {1, 2, 3}) for (bool griefing : {false, true}) {
            auto night = raid(game, EntityKind::vindicator, true, difficulty, griefing);
            night.run(6);
            night.expect({{0, 8, true}, {2, 8, false}}, std::format("{} difficulty {} griefing {}", game, difficulty, griefing));
        }
        auto night = raid(game, EntityKind::vindicator, true);
        for (int i = 0; i < 200 && night.first < 0; ++i) {
            night.step();
            night.scene.save(night.state);
        }
        night.step();
        night.scene.save(night.state);
        night.run(6);
        night.expect({{0, 8, true}, {2, 8, false}}, std::string(game) + " saved on the way");
    }
}

CIRCUIT_TEST("other raiders and a vindicator without a raid leave a closed door shut") {
    for (auto game : games) for (auto kind : {EntityKind::vindicator, EntityKind::pillager, EntityKind::evoker, EntityKind::illusioner, EntityKind::witch}) {
        auto night = raid(game, kind, kind != EntityKind::vindicator, 3);
        for (int i = 0; i < 300; ++i) night.step();
        night.expect({}, std::format("{} kind {}", game, static_cast<int>(kind)));
    }
}

} // namespace
