// SPDX-License-Identifier: AGPL-3.0-only
// The corridor of creatures/doors: what a spectator is sent while a zombie
// or a husk is at a door, in order and with its ticks.
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <map>
#include <set>

namespace circuit::test::avatar {
namespace {
using auth::Json;
using blocks::DoorKind;
constexpr BlockPos door{8, 0, 8};

// What was seen of the door, in ticks since the first crack.
struct Siege {
    std::vector<std::string> steps;
    std::vector<int> knocks, swings;
    bool begun() const { return !steps.empty(); }
};

struct Corridor {
    EntityKind kind{EntityKind::zombie};
    DoorKind wood{DoorKind::oak};
    std::uint8_t difficulty{3};
    bool griefing{true}, flag{true}, west{}, pursuit{};
    bool breaks() const { return griefing && flag && difficulty == 3 && wood != DoorKind::iron; }
};

Corridor corridor(std::string_view name) {
    const auto has = [&](std::string_view word) { return name.find(word) != name.npos; };
    return {has("husk") ? EntityKind::husk : EntityKind::zombie,
            has("copper") ? DoorKind::copper : has("iron") ? DoorKind::iron : DoorKind::oak,
            static_cast<std::uint8_t>(has("easy") ? 1 : has("normal") ? 2 : 3), !has("without griefing"),
            !has("without CanBreakDoors"), has("west"), has("pursuit")};
}

Siege recorded(const Json& value) {
    Siege out;
    int first{-1};
    for (const auto& row : value.find("events")->items()) {
        const auto& cells = row.items();
        const int tick = static_cast<int>(cells[0].as_number());
        const auto& what = cells[1].as_string();
        const auto number = [&](std::string_view key) { return static_cast<int>(cells[2].find(key)->as_number()); };
        const auto height = [&] { return static_cast<int>(cells[2].find("location")->find("y")->as_number()) + 40; };
        if (first < 0 && what != "block_break_animation") continue;
        if (first < 0) first = tick;
        if (what == "block_break_animation") out.steps.push_back(std::format("{} crack {} at {}", tick - first, number("destroyStage"), height()));
        else if (what == "world_event" && number("effectId") == 1019) out.knocks.push_back(tick - first);
        else if (what == "world_event") out.steps.push_back(std::format("{} event {} {} at {}", tick - first, number("effectId"), number("data"), height()));
        else if (what == "animation" && tick - first <= 242) out.swings.push_back(tick - first);
    }
    return out;
}

struct Lane : Host {
    Corridor set;
    Siege seen;
    int first{-1}, now{};
    bool placed{};

    static WorldDump world(const Corridor& set, std::int64_t seed) {
        WorldDump state{};
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        std::map<BlockPos, std::uint32_t> cells;
        for (int x = 1; x <= 15; ++x) for (int z = 7; z <= 9; ++z) for (int y = -1; y <= 2; ++y)
            if (y == -1 || y == 2 || z != 8 || x == 1 || x == 15) cells[{x, y, z}] = blocks::stone().raw();
        if (!set.pursuit) for (bool upper : {false, true}) cells[{door.x, door.y + upper, door.z}] = leaf(set, upper).raw();
        auto& home = state.level(level);
        home.blocks.assign(cells.begin(), cells.end());
        home.chunks.push_back({.pos = {0, 0}, .generation = 1});
        const auto add = [&](EntityKind kind, double x) -> gameplay::Entity& {
            auto& e = home.entities.emplace_back(kind);
            e.position = {x, 0., 8.5};
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {21, e.id.value};
            e.seeded = true;
            e.own_random = gameplay::LevelRandom(seed + static_cast<std::int64_t>(e.id.value)).state();
            return e;
        };
        auto& actor = add(set.kind, 2.5);
        actor.undead().persistent = true;
        actor.zombie().can_break_doors = set.flag;
        auto& target = add(EntityKind::villager, 14.5);
        target.mob().no_ai = target.mob().persistent = true;
        return state;
    }
    static BlockState leaf(const Corridor& set, bool upper) {
        return blocks::door(set.wood, set.west ? Direction::west : Direction::east, upper, set.west);
    }
    Lane(const char* version, const Corridor& s, const WorldDump& state)
        : Host(version, portal_rules, &state, 3, true, {}, false, 2, false, engine_under_test()), set(s) {
        queue.admit(ticket(903, {}, 1)).value();
        join();
        tick({SetDifficulty{set.difficulty}, SetGameRule{"mobGriefing", set.griefing}, SetGameRule{"doDaylightCycle", 0},
              SetGameRule{"doMobSpawning", 0}, SetDayTime{18000}});
        selected({});
    }
    void look() {
        ++now;
        for (const auto& body : selected({packet("block_destruction"), packet("level_event"), packet("animate")})) {
            protocol::Reader in(body);
            const auto type = in.varint().value();
            if (type == packet("block_destruction")) {
                (void)in.varint();
                const auto at = in.position().value();
                if (first < 0) first = now;
                seen.steps.push_back(std::format("{} crack {} at {}", now - first, static_cast<int>(in.i8().value()), at.y));
            } else if (type == packet("level_event")) {
                const auto what = in.i32().value();
                const auto at = in.position().value();
                const auto data = in.i32().value();
                // It can knock in the tick of the first crack, which is sent after the knock.
                if (first < 0) first = now;
                if (what == 1019) seen.knocks.push_back(now - first);
                else seen.steps.push_back(std::format("{} event {} {} at {}", now - first, what, data, at.y));
            } else if (first >= 0 && now - first <= 242) seen.swings.push_back(now - first);
        }
    }
    // The body has an id of the running world, not the one of the dump it was loaded from.
    double walked() const {
        const auto state = engine->dump();
        const auto& bodies = state.level(level).entities;
        const auto it = std::ranges::find(bodies, set.kind, &gameplay::Entity::kind);
        return it == bodies.end() ? 0 : it->position.x;
    }
    void run(int ticks) {
        for (int i = 0; i < ticks; ++i) {
            if (set.pursuit && !placed && walked() >= 5.5) {
                tick({place(door, leaf(set, false)), place(door.relative(Direction::up), leaf(set, true))});
                placed = true;
            } else tick();
            look();
            if (first >= 0 && now - first > 260) return;
        }
    }
};

std::string compare(const char* version, const std::string& name, const Json& value) {
    const auto set = corridor(name);
    const auto official = recorded(value);
    for (const auto* list : {&official.knocks, &official.swings}) for (const auto t : *list)
        if (t < 0) return "a recorded event before the first crack";
    if (official.begun() && !set.breaks()) return "the rules of the scene do not say that it may break the door";
    if (name.find("then") != name.npos) return {}; // creatures/door_controls
    Siege ours;
    for (int seed = 0; seed < (set.breaks() ? 12 : 2) && ours.steps.size() != 15; ++seed) {
        const auto state = Lane::world(set, 500 + 7 * seed);
        Lane lane(version, set, state);
        lane.run(set.breaks() ? 700 : 400);
        ours = lane.seen;
    }
    if (!set.breaks()) return ours.begun() ? "it beats at the door" : "";
    if (!ours.begun()) return "it never beats at the door";
    // A recording can end before the door falls, or the creature gives up.
    const auto count = official.begun() ? std::min(official.steps.size(), ours.steps.size()) : 0;
    for (std::size_t i = 0; i < count; ++i)
        if (official.steps[i] != ours.steps[i] && !official.steps[i].contains("crack -1")) return std::format("{} against the recorded {}", ours.steps[i], official.steps[i]);
    if (ours.steps.size() != 15) return std::format("{} steps", ours.steps.size());
    for (std::size_t i = 1; i < ours.swings.size(); ++i)
        if (ours.swings[i] - ours.swings[i - 1] < 7) return "its arm starts again too early";
    for (const auto t : ours.swings) if (!std::ranges::contains(ours.knocks, t)) return "its arm moves without a knock";
    return {};
}

CIRCUIT_TEST("a spectator is sent the cracks, knocks and the fall of a door as recorded") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        replay_probe("creatures/doors", std::string(version).substr(5), [&](const std::string& name, const Json& value) -> std::string {
            if (!name.starts_with("zombie") && !name.starts_with("husk")) return {};
            return compare(version, name, value);
        });
}
} // namespace
} // namespace circuit::test::avatar
