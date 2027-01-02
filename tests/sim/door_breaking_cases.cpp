// SPDX-License-Identifier: AGPL-3.0-only
// Creatures that beat at a door until it falls. The times are those of
// creatures/breakers, creatures/doors and creatures/door_controls on both
// official servers.
#include "species_scene.hpp"
#include <map>
#include <set>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
using blocks::DoorKind;
constexpr BlockPos door{56, 64, 8};

struct Setting {
    EntityKind kind{EntityKind::zombie};
    DoorKind wood{DoorKind::oak};
    std::uint8_t difficulty{3};
    bool griefing{true}, flag{true}, west{}, target{true};
    std::int64_t seed{4411};
};

// A corridor of stone with a door in the middle, a creature at its west end
// and a villager without a mind at the other one.
struct Corridor {
    Scene scene;
    EntityId walker{};
    WorldDump state;

    Corridor(std::string_view game, const Setting& s) : scene(game) {
        state = scene.step({SetDifficulty{s.difficulty}, SetGameRule{"mobGriefing", s.griefing}});
        std::map<BlockPos, std::uint32_t> cells;
        for (int x = 49; x <= 62; ++x) for (int z = 7; z <= 9; ++z) for (int y = 63; y <= 66; ++y)
            if (y == 63 || y == 66 || z != 8 || x == 49 || x == 62) cells[{x, y, z}] = blocks::stone().raw();
        for (bool upper : {false, true})
            cells[{door.x, door.y + upper, door.z}] =
                blocks::door(s.wood, s.west ? Direction::west : Direction::east, upper, s.west).raw();
        state.level(level).blocks.assign(cells.begin(), cells.end());
        auto& e = put(state, s.kind, {50.5, 64., 8.5}, s.seed);
        if (e.undead_family()) {
            e.undead().no_gravity = false;
            e.zombie().can_break_doors = s.flag;
        } else e.hostile_mob().no_gravity = false;
        walker = e.id;
        if (s.target) put(state, EntityKind::villager, {60.5, 64., 8.5}, 4412, true);
        scene.open(state);
    }
    std::vector<TraceRecord> step(std::vector<CommandBody> input = {}) {
        state = scene.step(std::move(input));
        return scene.strict->events();
    }
    [[nodiscard]] BlockState at(BlockPos p) { return *scene.strict->block(level, p); }
    // The creature in the state that the next opening starts from.
    Entity& actor() { return *std::ranges::find(state.level(level).entities, walker, &Entity::id); }
    // Until the first crack.
    bool begins(int ticks = 200) {
        for (int i = 0; i < ticks; ++i) {
            const auto cracks = of_kind(step(), TraceKind::door_crack);
            if (cracks.empty()) continue;
            require(cracks.size() == 1 && cracks[0].a == walker.value && cracks[0].b == 1 && !cracks[0].c &&
                    cracks[0].pos == door.relative(Direction::up), "the first crack is on the upper half");
            return true;
        }
        return false;
    }
};

// Follows one creature at the door. False when it gives up before.
bool falls(Corridor& c, const std::string& name, int& knocks) {
    int swung = -9;
    for (int tick = 1; tick <= 242; ++tick) {
        const auto events = c.step();
        const auto cracks = of_kind(events, TraceKind::door_crack);
        if (tick < 239 && cracks.size() == 1 && !cracks[0].b) return false;
        const bool due = tick == 242 || (tick + 1) % 24 == 0;
        require(cracks.size() == due && (!due || cracks[0].b == (tick == 242 ? 0u : (tick + 1) / 24 + 1u)),
                std::format("{}: cracks {} ticks after the first", name, tick));
        for (const auto& e : of_kind(events, TraceKind::level_event)) knocks += e.a == 1019;
        if (!of_kind(events, TraceKind::hostile_attack).empty()) {
            require(tick - swung >= 7, name + ": the arm swings on");
            swung = tick;
        }
        const bool down = c.at(door).is_air();
        require(down == (tick >= 239) && down == c.at(door.relative(Direction::up)).is_air(), name + ": both halves fall at once");
        if (tick == 239) {
            std::vector<std::pair<std::uint64_t, int>> heard;
            for (const auto& e : of_kind(events, TraceKind::level_event)) if (e.a != 1019) heard.emplace_back(e.a, e.pos.y);
            require(heard == std::vector<std::pair<std::uint64_t, int>>{{2001, 64}, {1021, 65}, {2001, 65}}, name + ": what one hears");
            require(std::ranges::count(c.state.level(level).entities, EntityKind::item, &Entity::kind) == 1, name + ": one door drops");
        }
        if (tick == 100 || tick == 240) c.scene.save(c.state);
    }
    return true;
}

CIRCUIT_TEST("a door falls after 240 ticks of a zombie or a husk, with a crack every 24") {
    int knocks{}, runs{}, down{};
    for (auto game : games) for (const auto& way : {Setting{}, Setting{.kind = EntityKind::husk, .west = true},
                                                     Setting{.kind = EntityKind::husk, .wood = DoorKind::copper}}) {
        const auto name = std::format("{} {} west {}", game, static_cast<int>(way.kind), way.west);
        for (int tries = 0;; ++tries) {
            require(tries < 8, name + ": it always gives up");
            auto set = way;
            set.seed = 90 + runs++;
            Corridor c(game, set);
            require(c.begins(), name + ": it never reached the door");
            if (!falls(c, name, knocks)) continue;
            ++down;
            for (int i = 0; i < 60 && entity_in(c.state, c.walker)->position.x < 58.; ++i) c.step();
            require(entity_in(c.state, c.walker)->position.x >= 58., name + ": it goes on to its victim");
            break;
        }
    }
    // Twelve of 240 ticks on average.
    require(knocks > 7 * down && knocks < 17 * runs, std::format("{} knocks in {} runs", knocks, runs));
}

CIRCUIT_TEST("a door stands below Hard, without griefing, of iron and before one that cannot break it") {
    for (auto game : games) for (const auto& way : {Setting{.difficulty = 1}, Setting{.difficulty = 2}, Setting{.griefing = false},
                                                     Setting{.wood = DoorKind::iron}, Setting{.flag = false}}) {
        Corridor c(game, way);
        require(!c.begins(300), std::format("{}: cracks on difficulty {}", game, way.difficulty));
        require(!c.at(door).is_air(), "the door stands");
        // A creature with the flag plans through the door and stops at it.
        if (way.flag && way.wood != DoorKind::iron)
            require(std::abs(entity_in(c.state, c.walker)->position.x - 55.7) < .01, "it waits at the leaf");
    }
}

CIRCUIT_TEST("the cracks go with the door but not with a life, and the next attempt begins anew") {
    for (auto game : games) for (int how = 0; how < 3; ++how) {
        const auto name = std::format("{} way {}", game, how);
        Corridor c(game, {.seed = 300});
        require(c.begins(), name + ": it never reached the door");
        for (int i = 0; i < 40; ++i) require(of_kind(c.step(), TraceKind::door_crack).size() == (i == 22), name + ": undisturbed");
        std::vector<CommandBody> input;
        if (how == 0) input = {place(door, blocks::air())};
        if (how == 1) c.actor().zombie().health = 0;
        if (how == 2) c.actor().position = {52.5, 64., 8.5};
        if (how) c.scene.open(c.state);
        const auto cracks = of_kind(c.step(std::move(input)), TraceKind::door_crack);
        if (how == 1) {
            require(cracks.empty(), name + ": the dead one's cracks stay");
            for (int i = 0; i < 25; ++i) require(of_kind(c.step(), TraceKind::door_crack).empty(), name + ": for good");
            continue;
        }
        require(cracks.size() == 1 && !cracks[0].b && cracks[0].a == c.walker.value, name + ": the cracks go at once");
        if (how == 2) require(c.begins(), name + ": a new beginning");
    }
}

CIRCUIT_TEST("a door falls in its time after mobGriefing ends and after another one takes its place") {
    for (auto game : games) {
        for (int seed = 500;; ++seed) {
            require(seed < 508, "it always gives up");
            Corridor c(game, {.seed = seed});
            require(c.begins(), "it never reached the door");
            bool gone{};
            for (int i = 0; i < 40; ++i) for (const auto& e : of_kind(c.step(), TraceKind::door_crack)) gone |= !e.b;
            if (gone) continue;
            // The flag of the creature can change too, and the world still saves.
            c.actor().zombie().can_break_doors = false;
            c.scene.save(c.state);
            c.step({SetGameRule{"mobGriefing", 0}, place(door.relative(Direction::up), blocks::air()), place(door, blocks::air()),
                    place(door, blocks::door(DoorKind::copper, Direction::east, false)),
                    place(door.relative(Direction::up), blocks::door(DoorKind::copper, Direction::east, true))});
            int left = 198;
            for (; left && !gone; --left) for (const auto& e : of_kind(c.step(), TraceKind::door_crack)) gone |= !e.b;
            if (gone) continue;
            require(c.at(door).is_air(), "the copper door falls when the wooden one would have");
            break;
        }
    }
}

} // namespace
