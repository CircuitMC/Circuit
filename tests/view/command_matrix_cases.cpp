// SPDX-License-Identifier: AGPL-3.0-only
#include "matrix_fixture.hpp"
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>

// Commands produce sequences of records that no other rule produces. Every
// kind of entity goes through them, and the sessions must accept each record.
namespace circuit::test::scene {
namespace {
std::string summon(const std::string& kind, int x = 5, int z = 5) { return std::format("summon {} {}.5 0 {}.5", kind, x, z); }
// Not every kind takes tags at its birth.
std::string label(const std::string& kind, int n) {
    std::string known;
    for (int i = 0; i <= 8; ++i) known += std::format(",tag=!t{}", i);
    return std::format("tag @e[type={}{},limit=1] add t{}", kind, known, n);
}
const std::string clean = "kill @e[type=!player]";

// The ordinary summons in the command recordings for both releases.
// Other combinations also exercise refusal paths, without assuming that
// an arbitrary kind can be summoned or will stay alive to be labelled.
bool recorded(std::string_view kind) {
    constexpr std::array<std::string_view, 10> kinds{"armor_stand", "chicken", "cow", "husk", "minecart",
                                                    "mooshroom", "oak_boat", "pig", "sheep", "villager"};
    return std::ranges::contains(kinds, kind);
}

bool setup(Matrix& m, const std::string& what, const std::vector<std::string>& commands, bool required) {
    const auto count = m.run(what, commands, 0);
    const bool complete = count && std::cmp_equal(*count, commands.size());
    if (required) require(complete, std::format("{} {}: expected {} successes, got {}", m.version, what, commands.size(), count.value_or(-1)));
    return complete;
}

EntityId tagged(Matrix& m, std::string_view kind, std::string_view tag) {
    const auto world = m.h->engine->dump();
    EntityId id{};
    for (const auto& body : world.level(level).entities) {
        if (!std::ranges::contains(body.tags().values(), tag)) continue;
        require(!id.value && entity_kind_name(body.kind) == "minecraft:" + std::string(kind), "one intended target");
        id = body.id;
    }
    require(id.value, std::format("{} {} has tag {}", m.version, kind, tag));
    return id;
}

// commands/move, ride and damage record these transitions on both releases.
// Keep them in the ordinary sample even when a stride skips a participant.
CIRCUIT_TEST("the command matrix checks passengers, a refused second ride and damage") {
    sweep(0, [](Matrix& m) {
        const auto run = [&](const std::string& text, int expected = 1) {
            require(m.run(text, {text}, 0) == expected, std::format("{}: {} expected {} successes", m.version, text, expected));
        };
        run(summon("pig", 3, 3));
        run(summon("minecart", 7, 3));
        run(label("pig", 0));
        run(label("minecart", 1));
        const auto pig = tagged(m, "pig", "t0");
        const auto cart = tagged(m, "minecart", "t1");
        const auto seat = [&] { return m.h->engine->entity(level, cart).value().vehicle_ride().read().seats[0]; };
        run("ride @e[tag=t0,limit=1] mount @e[tag=t1,limit=1]");
        require(seat().creature == pig, "the intended pig rides the intended cart");
        run("tp @e[tag=t0] 8.5 0 5.5");
        require(!seat().occupied(), "moving the passenger empties the cart");
        run("ride @e[tag=t0,limit=1] dismount", 0);
        run("ride @p mount @e[tag=t1,limit=1]");
        run("ride @p mount @e[tag=t1,limit=1]", 0);
        require(seat().player == player && m.h->engine->player(player).value().avatar->vehicle == cart,
                "the second attempt leaves the player seated");
        run("ride @p dismount");
        require(!seat().occupied() && !m.h->engine->player(player).value().avatar->vehicle.value, "both ends dismounted");
        run("damage @e[tag=t0,limit=1] 3");
        require(m.h->engine->entity(level, pig).value().animal_health() == 7.f, "the recorded pig health");
    });
}

CIRCUIT_TEST("every kind of entity is shown after a summon and leaves by a command") {
    sweep(1, [](Matrix& m) {
        std::string absent;
        const auto protocol_id = m.h->bundle.protocol;
        const auto* tables = protocol::ContentTables::for_protocol(protocol_id);
        for (std::uint8_t i = 1; i < entity_kind_count; ++i) {
            const auto key = static_cast<EntityKind>(i);
            if (protocol_id == 769 && key == EntityKind::happy_ghast) continue;
            const auto name = protocol_id == 769 && key == EntityKind::splash ? "minecraft:potion" : entity_kind_name(key);
            const auto type = tables->entity_type(name);
            require(type.has_value(), std::format("{}: no client type for kind {} ({})", m.version, i, name));
            const std::string kind(name.substr(10));
            m.open();
            auto command = summon(kind);
            // Use the stack from commands/sdata. An empty item is discarded.
            if (key == EntityKind::item) command += R"( {Item:{id:"minecraft:diamond",count:3},PickupDelay:40})";
            const auto n = m.run("summon " + kind, {command}, 12);
            const bool required = recorded(kind) || key == EntityKind::item;
            if (required) require(n == 1, std::format("{} summon {}", m.version, kind));
            // Markers stay on the server. A command can also succeed and
            // leave no body to publish, for example on an immediate impact.
            if (n == 1 && key != EntityKind::marker && !m.shown.contains(*type)) {
                const auto world = m.h->engine->dump();
                if (required || std::ranges::any_of(world.level(level).entities, [key](const auto& e) { return e.kind == key; }))
                    m.failures[std::format("{}: no client appearance", m.version)].insert(kind);
            }
            if (n && !*n) absent += " " + kind;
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
                // Killed entities can retain their tags through the next batch.
                m.open();
                std::vector<std::string> births, labels, hits;
                for (std::size_t i = first; i < std::min(all.size(), first + group); ++i) {
                    const int n = static_cast<int>(i - first);
                    births.push_back(summon(kind, 2 + n % 4 * 2, 4 + n / 4 * 3));
                    labels.push_back(label(kind, n));
                    hits.push_back(std::format("damage @e[tag=t{},limit=1] {} {}", n, amount, all[i]));
                }
                const auto what = std::format("{} of {} from {}", amount, kind, all[first]);
                if (setup(m, "summon " + what, births, recorded(kind)) && setup(m, "label " + what, labels, recorded(kind))) {
                    if (recorded(kind))
                        for (std::size_t i = 0; i < hits.size(); ++i) tagged(m, kind, std::format("t{}", i));
                    m.run(what, hits, 3);
                }
                // Immunity to this group says nothing about the next group.
                m.run(what, {clean}, 1);
            }
        }
    });
}

CIRCUIT_TEST("every kind of entity rides, turns, travels and is hurt by others by command") {
    sweep(1, [](Matrix& m) {
        std::size_t turn = 0;
        for (const auto& kind : kinds(m, 4)) for (std::size_t i = 0; i < (full() ? 4 : 1); ++i) {
            m.open();
            const std::string mount = std::array{"pig", "minecart", "oak_boat", "camel"}[turn++ % 4];
            const auto step = [&](const char* what, std::vector<std::string> commands, int ticks = 2) {
                const auto name = std::format("{} {} on {}", what, kind, mount);
                if (!ticks) return setup(m, name, commands, recorded(kind));
                const auto count = m.run(name, commands, ticks);
                if (std::string_view(what) == "mount" && kind == "pig" && mount == "minecart") {
                    require(count == 1, name);
                    const auto cart = tagged(m, mount, "t1");
                    require(m.h->engine->entity(level, cart).value().vehicle_ride().read().seats[0].creature == tagged(m, kind, "t0"), name);
                }
                return count.value_or(0) > 0;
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
            m.open();
            const auto step = [&](const char* what, std::vector<std::string> commands, int ticks = 2) {
                const auto name = std::format("{} with {}", what, kind);
                if (!ticks) return setup(m, name, commands, recorded(kind));
                const auto count = m.run(name, commands, ticks);
                if (std::string_view(what) == "seat" && kind == "minecart") {
                    require(count == 1, name);
                    const auto cart = tagged(m, kind, "t0");
                    require(m.h->engine->player(player).value().avatar->vehicle == cart &&
                            m.h->engine->entity(level, cart).value().vehicle_ride().read().seats[0].player == player, name);
                }
                return count.value_or(0) > 0;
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
            m.open();
            const std::string wound = wounds[turn++ % wounds.size()];
            const auto what = wound + " of " + kind;
            const auto n = m.run(what, {"setblock 2 0 4 activator_rail[powered=true]", "setblock 2 0 5 redstone_block", summon(kind, 6, 6)}, 0);
            if (recorded(kind)) require(n == 3, "command minecart setup: " + what);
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
