// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>
#include <map>
#include <set>

// Commands produce sequences of records that no other rule produces. Every
// kind of entity goes through them, and the sessions must accept each record.
namespace circuit::test::scene {
namespace {
// Runs commands by blocks that are placed in one tick, in the given order.
// A world that failed is replaced, so one case reports every failure.
struct Matrix {
    explicit Matrix(const char* release, std::uint8_t mode) : version(release), mode(mode) { open(); }
    void open() {
        h = std::make_unique<Scene>(version, mode);
        h->tick({SetGameRule{"keepInventory", 1}, SetGameRule{"doImmediateRespawn", 1}, SetGameRule{"doMobLoot", 0},
                 SetGameRule{"mobGriefing", 0}, SetGameRule{"doFireTick", 0}});
        used = 0;
    }
    // Returns how many of the commands succeeded, or nothing after a failure.
    std::optional<int> run(const std::string& what, const std::vector<std::string>& commands, int ticks) {
        try {
            std::vector<CommandBody> bodies;
            for (std::size_t i = 0; i < used; ++i) bodies.push_back(h->cell(at(i), "air"));
            const auto user = h->engine->player(player);
            if (user && user->avatar && user->avatar->living.dead) {
                h->input(h->play("client_command").varint(0).take());
                h->tick();
            }
            if (used) h->tick(std::move(bodies));
            bodies.clear();
            for (std::size_t i = 0; i < commands.size(); ++i)
                bodies.push_back(h->cell(at(i), std::format("command_block{{auto:1b,Command:'{}'}}", commands[i])));
            used = commands.size();
            h->tick(std::move(bodies));
            h->tick();
            int passed = 0;
            for (std::size_t i = 0; i < used; ++i) {
                const auto box = h->engine->block_entity(level, at(i));
                require(box && *box && (**box).program, "the command block is in place");
                passed += (**box).program->success > 0;
            }
            for (int i = 0; i < ticks; ++i) h->tick();
            for (const auto& frame : h->selected({h->packet("keep_alive")}))
                h->input(h->play("keep_alive").i64(protocol::open_packet(frame)->fields.i64().value()).take());
            return passed;
        } catch (const std::exception& e) {
            failures[std::format("{}: {}", version, e.what())].insert(what);
            open();
            return {};
        }
    }
    static BlockPos at(std::size_t i) { return {-6 + static_cast<int>(i % 6), 0, -6 + static_cast<int>(i / 6)}; }
    const char* version;
    std::uint8_t mode;
    std::unique_ptr<Scene> h;
    std::size_t used{};
    std::map<std::string, std::set<std::string>> failures;
};

// Runs the same commands on every release and reports all failures at once.
template <class Body> void sweep(std::uint8_t mode, Body body) {
    std::map<std::string, std::set<std::string>> failures;
    for (auto version : releases) {
        Matrix m(version, mode);
        body(m);
        failures.merge(m.failures);
    }
    std::string text;
    for (const auto& [error, places] : failures) {
        text += "\n" + error + " (" + std::to_string(places.size()) + ")";
        int shown = 0;
        for (const auto& place : places) if (shown++ < 12) text += "\n    " + place;
    }
    require(failures.empty(), text);
}

// All combinations take half an hour. A normal run takes a part of them, with
// other kinds on each release. CIRCUIT_MATRIX=full runs everything.
bool full() {
    const char* choice = std::getenv("CIRCUIT_MATRIX");
    return choice && std::string_view(choice) == "full";
}

std::vector<std::string> kinds(const Matrix& m, std::size_t stride) {
    std::vector<std::string> out;
    for (std::uint8_t i = 0; i < entity_kind_count; ++i)
        if (const auto name = entity_kind_name(static_cast<EntityKind>(i)); !name.empty() && name != "player")
            out.emplace_back(name.starts_with("minecraft:") ? name.substr(10) : name);
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
    if (full()) return out;
    std::vector<std::string> part;
    for (std::size_t i = m.version == releases[0] ? 0 : stride / 2; i < out.size(); i += stride) part.push_back(out[i]);
    return part;
}
std::string summon(const std::string& kind, int x = 5, int z = 5) { return std::format("summon {} {}.5 0 {}.5", kind, x, z); }
// Not every kind takes tags at its birth.
std::string label(const std::string& kind, int n) {
    std::string known;
    for (int i = 0; i <= 8; ++i) known += std::format(",tag=!t{}", i);
    return std::format("tag @e[type={}{},limit=1] add t{}", kind, known, n);
}
const std::string clean = "kill @e[type=!player]";

CIRCUIT_TEST("every kind of entity is shown after a summon and leaves by a command") {
    sweep(1, [](Matrix& m) {
        std::string absent;
        for (const auto& kind : kinds(m, 4)) {
            if (const auto n = m.run("summon " + kind, {summon(kind)}, 12); n && !*n) absent += " " + kind;
            m.run("kill " + kind, {"kill @e[type=" + kind + "]"}, 22);
            m.run("clear " + kind, {clean}, 1);
        }
        if (full()) std::cout << m.version << " cannot summon" << absent << '\n';
    });
}

CIRCUIT_TEST("every damage type can hurt and kill every kind of entity by command") {
    sweep(1, [](Matrix& m) {
        std::set<std::string> types;
        for (std::uint8_t i = 0; i < harm_count; ++i) types.emplace(player::damage_type(static_cast<Harm>(i)));
        const std::vector<std::string> all(types.begin(), types.end());
        constexpr std::size_t group = 8;
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 2)) for (const char* amount : {"0.5", "2000"}) {
            const auto start = full() ? 0 : turn++ * group % all.size();
            for (std::size_t first = start; first < (full() ? all.size() : start + 1); first += group) {
                std::vector<std::string> births, labels, hits;
                for (std::size_t i = first; i < std::min(all.size(), first + group); ++i) {
                    const int n = static_cast<int>(i - first);
                    births.push_back(summon(kind, 2 + n % 4 * 2, 4 + n / 4 * 3));
                    labels.push_back(label(kind, n));
                    hits.push_back(std::format("damage @e[tag=t{},limit=1] {} {}", n, amount, all[i]));
                }
                const auto what = std::format("{} of {} from {}", amount, kind, all[first]);
                if (!m.run(what, births, 0).value_or(0) || !m.run(what, labels, 0)) break;
                const auto hurt = m.run(what, hits, 3);
                m.run(what, {clean}, 1);
                if (hurt && !*hurt) break; // not a living entity
            }
        }
    });
}

CIRCUIT_TEST("every kind of entity rides, turns, travels and is hurt by others by command") {
    sweep(1, [](Matrix& m) {
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? 4 : 1); ++i) {
            const std::string mount = std::array{"pig", "minecart", "oak_boat", "camel"}[turn++ % 4];
            const auto step = [&](const char* what, std::vector<std::string> commands, int ticks = 2) {
                return m.run(std::format("{} {} on {}", what, kind, mount), commands, ticks).has_value();
            };
            step("birth", {summon(kind, 4, 4), summon(mount, 6, 6), summon("zombie", 8, 8)}, 0) &&
            step("labels", {label(kind, 0), label(mount, 1), label("zombie", 2)}, 0) &&
            step("mount", {"ride @e[tag=t0,limit=1] mount @e[tag=t1,limit=1]"}) &&
            step("turn", {"rotate @e[tag=t1,limit=1] 90 0", "tp @e[tag=t1] 3 0 7", "tag @e add seen"}) &&
            step("hurt", {"damage @e[tag=t0,limit=1] 1 mob_attack by @e[tag=t2,limit=1]",
                          "damage @e[tag=t1,limit=1] 1 arrow by @p"}) &&
            step("passenger", {"tp @e[tag=t0] 5 1 5"}) &&
            step("again", {"ride @e[tag=t0,limit=1] mount @e[tag=t1,limit=1]", "ride @e[tag=t0,limit=1] dismount",
                           "ride @e[tag=t0,limit=1] mount @e[tag=t1,limit=1]", "enchant @e[tag=t0] unbreaking",
                           "effect give @e[tag=t0] instant_damage", "effect give @e[tag=t1] speed"}) &&
            step("leave", {"execute in minecraft:the_nether run tp @e[tag=t1] 5 64 5"}, 3) &&
            step("return", {"execute in minecraft:the_nether run tp @e[tag=t0] 5 70 5", "execute in minecraft:overworld run tp @e[tag=t0] 5 0 5"}, 3) &&
            step("death", {"damage @e[tag=t1,limit=1] 2000 player_attack by @p", "damage @e[tag=t0,limit=1] 2000 trident by @p from @e[tag=t2,limit=1]"}, 4);
            step("clear", {clean}, 1);
        }
    });
}

CIRCUIT_TEST("a player is hurt, killed, seated and moved by command among every kind of entity") {
    sweep(0, [](Matrix& m) {
        for (const auto& kind : kinds(m, 4)) {
            const auto step = [&](const char* what, std::vector<std::string> commands, int ticks = 2) {
                return m.run(std::format("{} with {}", what, kind), commands, ticks).has_value();
            };
            step("birth", {summon(kind)}, 0) && step("label", {label(kind, 0)}, 0) &&
            step("seat", {"ride @p mount @e[tag=t0,limit=1]"}) &&
            step("vehicle", {"tp @e[tag=t0] 6 0 3 45 0", "damage @p 1 mob_projectile by @e[tag=t0,limit=1]"}) &&
            step("move", {"tp @p 3 0 3", "rotate @p 10 10", "spreadplayers 0 0 1 4 false @p"}) &&
            step("both", {"ride @p mount @e[tag=t0,limit=1]", "damage @e[tag=t0,limit=1] 2000 explosion by @p", "damage @p 1 thorns by @e[tag=t0,limit=1]"}) &&
            step("death", {"damage @p 2000 mob_attack by @e[tag=t0,limit=1]"}, 4);
            step("clear", {clean, "effect clear @p"}, 1);
        }
    });
}

CIRCUIT_TEST("a command minecart hurts and kills every kind of entity") {
    sweep(1, [](Matrix& m) {
        constexpr std::array wounds{"1 generic", "1 drown", "1 lava", "1 arrow by @p", "2000 magic", "2000 thorns by @p"};
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? wounds.size() : 1); ++i) {
            const std::string wound = wounds[turn++ % wounds.size()];
            const auto what = wound + " of " + kind;
            const auto n = m.run(what, {"setblock 2 0 4 activator_rail[powered=true]", "setblock 2 0 5 redstone_block", summon(kind, 6, 6)}, 0);
            if (!n || *n < 3) {
                m.run(what, {"setblock 2 0 5 air", "setblock 2 0 4 air", clean}, 0);
                break;
            }
            m.run(what, {"summon command_block_minecart 2.5 0.0625 4.5 {Command:\"damage @e[type=" + kind + ",limit=1] " + wound + "\"}"}, 10);
            m.run(what, {"setblock 2 0 5 air", "setblock 2 0 4 air", clean}, 1);
        }
    });
}
} // namespace
} // namespace circuit::test::scene
