// SPDX-License-Identifier: AGPL-3.0-only
// A command never leaves a world that cannot be saved or opened again.
#include "command_machine.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;

struct World : Machine {
    explicit World(std::string_view version, const Pack& pack) : Machine(version, pack) {
        (*this)("difficulty hard");
        step({ticket(13, {}, 1)}, DimensionId::the_nether);
        step({ticket(14, {}, 1)}, DimensionId::the_end);
        for (int i = 0; i < 5; ++i) step();
    }
    // Runs one command as alice and saves the world directly after it.
    WorldDump operator()(std::string_view line, int ticks = 3) {
        step({run(line)});
        kept(line, ticks);
        return strict->dump();
    }
    std::size_t count(DimensionId level, EntityKind kind) const {
        return static_cast<std::size_t>(std::ranges::count(strict->dump().level(level).entities, kind, &Entity::kind));
    }
};

template <class Check> void on_both(Check check) {
    Pack pack;
    pack.add("line", "say x");
    std::string failures;
    for (const auto version : versions) {
        try {
            World world(version, pack);
            check(world, version == versions[1]);
        } catch (const std::exception& error) {
            failures += std::string(error.what()) + "\n";
        }
    }
    require(failures.empty(), failures);
}

CIRCUIT_TEST("an animal that does not walk is saved in every dimension that a command moves it to") {
    struct Sample {
        std::string_view name;
        EntityKind kind;
        std::string_view data;
    };
    for (const auto& [species, kind, data] : {
             Sample{"pig", EntityKind::pig, "NoAI:1b,NoGravity:1b"}, {"cow", EntityKind::cow, "NoAI:1b,NoGravity:1b"},
             {"sheep", EntityKind::sheep, "NoAI:1b,NoGravity:1b"}, {"chicken", EntityKind::chicken, "NoAI:1b,NoGravity:1b"},
             {"pig", EntityKind::pig, ""}, {"cow", EntityKind::cow, ""}, {"sheep", EntityKind::sheep, ""}, {"chicken", EntityKind::chicken, ""}})
        on_both([&](World& w, bool) {
            if (data.empty()) {
                // With AI and a speed of zero, as local commands create them.
                circuit::contracts::SpawnAnimal still{
                    .species = kind == EntityKind::pig ? AnimalSpecies::pig : kind == EntityKind::cow ? AnimalSpecies::cow :
                        kind == EntityKind::sheep ? AnimalSpecies::sheep : AnimalSpecies::chicken,
                    .position = {8.5, 70, 8.5}};
                (kind == EntityKind::cow ? still.controlled_cow : still.controlled_livestock) = true;
                if (kind == EntityKind::chicken) still.egg_lay_time = 6800;
                w.step({still});
                w.kept(species);
            } else w(std::format("summon {} 8 70 8 {{{}}}", species, data));
            require(w.count(DimensionId::overworld, kind) == 1, std::format("{} with {} appears", species, data));
            for (const auto& [name, level] : {std::pair{"the_nether", DimensionId::the_nether}, {"the_end", DimensionId::the_end},
                                             {"overworld", DimensionId::overworld}}) {
                w(std::format("execute in minecraft:{} run tp @e[type={}] 5 70 5", name, species));
                require(w.count(level, kind) == 1, std::format("{} with {} arrives in {}", species, data, name));
            }
        });
}

CIRCUIT_TEST("a cart takes its pig without AI to another dimension and back") {
    on_both([](World& w, bool) {
        w("setblock 8 69 8 stone");
        w("execute in minecraft:the_nether run setblock 5 69 5 stone");
        w("summon minecart 8.5 70 8.5 {Tags:[p],Passengers:[{id:'minecraft:pig',NoAI:1b}]}");
        w("execute in minecraft:the_nether run tp @e[tag=p] 5 70 5");
        require(w.count(DimensionId::the_nether, EntityKind::pig) == 1, "the pig rides along");
        w("execute in minecraft:overworld run tp @e[tag=p] 5 70 5");
        require(w.count(DimensionId::overworld, EntityKind::pig) == 1, "the pig comes back");
    });
}

CIRCUIT_TEST("a frame or painting of a summon hangs only in a loaded column") {
    on_both([](World& w, bool modern) {
        for (const std::string_view kind : {"item_frame", "glow_item_frame", "painting"}) {
            w(modern ? std::format("summon {} 8 70 8 {{block_pos:[I;100000,64,0]}}", kind) :
                       std::format("summon {} 8 70 8 {{TileX:100000,TileY:64,TileZ:0}}", kind));
        }
    });
}

CIRCUIT_TEST("the owner of a summoned projectile is a player only when a player has the identity") {
    on_both([](World& w, bool) {
        const auto player = std::format("[I;{},{},{},{}]", static_cast<std::int32_t>(alice.hi >> 32), static_cast<std::int32_t>(alice.hi),
                                        static_cast<std::int32_t>(alice.lo >> 32), static_cast<std::int32_t>(alice.lo));
        w("summon zombie 3.5 70 3.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,UUID:[I;1,2,3,4]}");
        for (const std::string& owner : {player, std::string("[I;1,2,3,4]"), std::string("[I;5,6,7,8]")})
            for (const std::string_view kind : {"trident", "arrow", "spectral_arrow", "snowball", "egg", "ender_pearl", "experience_bottle",
                                                "splash_potion", "potion", "fireball", "small_fireball", "wind_charge"})
                for (const std::string_view more : {"", ",pickup:1b", ",pickup:2b"})
                    w(std::format("summon {} 12.5 90 12.5 {{Owner:{}{}}}", kind, owner, more));
    });
}

CIRCUIT_TEST("riders of a summon are seated only where the world can be opened again") {
    on_both([](World& w, bool) {
        // The columns at the edge are loaded and do not tick.
        for (const int x : {8, 24, 40, 56}) {
            const auto summon = [&](std::string_view kind, std::string_view data) { w(std::format("summon {} {}.5 70 8.5 {{{}}}", kind, x, data)); };
            summon("minecart", "Passengers:[{id:'minecraft:skeleton_horse',Passengers:[{id:'minecraft:skeleton'}]}]");
            summon("oak_boat", "Passengers:[{id:'minecraft:skeleton_horse',Passengers:[{id:'minecraft:skeleton'}]},{id:'minecraft:pig'}]");
            summon("skeleton_horse", "Age:-100,Passengers:[{id:'minecraft:skeleton'}]");
            summon("skeleton_horse", "Passengers:[{id:'minecraft:skeleton'}]");
            summon("skeleton_horse", "Passengers:[{id:'minecraft:skeleton',Health:0f}]");
            summon("ravager", "Passengers:[{id:'minecraft:pillager'}]");
            summon("minecart", "Passengers:[{id:'minecraft:ravager',Passengers:[{id:'minecraft:pillager'}]}]");
            summon("minecart", "Passengers:[{id:'minecraft:cow',Age:-100}]");
            summon("minecart", "Passengers:[{id:'minecraft:skeleton_horse',Tags:[h]}]");
            summon("skeleton", "Tags:[r]");
            w("ride @e[tag=r,limit=1] mount @e[tag=h,limit=1]");
            w("tag @e remove r");
            w("tag @e remove h");
        }
        w("execute in minecraft:the_nether run tp @e[type=!player] 5 70 5");
        w("execute in minecraft:overworld run tp @e[type=!player] 40 70 8");
    });
}

CIRCUIT_TEST("an item at a portal forgets the trip when a command takes it to another dimension") {
    on_both([](World& w, bool) {
        for (const std::string_view gate : {"end_portal", "nether_portal"})
            for (const std::string_view level : {"the_nether", "the_end", "overworld"})
                for (const std::string_view target : {"the_nether", "the_end", "overworld"})
                    for (int wait = 0; wait < 4; ++wait) {
                        w.step({w.run(std::format("execute in minecraft:{} run setblock 8 70 8 {}", level, gate))});
                        w.step({w.run(std::format("execute in minecraft:{} run summon item 8.5 70.1 8.5 "
                                                  "{{NoGravity:1b,Tags:[i],Item:{{id:'minecraft:dirt',count:1}}}}", level))});
                        for (int i = 0; i < wait; ++i) w.step();
                        w(std::format("execute in minecraft:{} run tp @e[tag=i] 3 80 3", target));
                        w("kill @e[tag=i]");
                    }
    });
}

CIRCUIT_TEST("every kind that a summon creates can be saved in every dimension that a command moves it to") {
    on_both([](World& w, bool) {
        std::string failures;
        const auto clean = w.strict->dump();
        std::size_t summoned = 0;
        for (std::uint8_t i = 1; i < circuit::gameplay::entity_kind_count; ++i) {
            const auto kind = static_cast<EntityKind>(i);
            const auto name = circuit::gameplay::entity_kind_name(kind);
            for (const std::string_view level : {"the_nether", "the_end", "overworld"}) {
                const auto before = w.count(DimensionId::overworld, kind);
                w.step({w.run(std::format("summon {} 8.5 100 8.5 {{Tags:[p]}}", name))});
                if (w.count(DimensionId::overworld, kind) > before) ++summoned;
                if (w.strict->dump().overworld().entities.empty()) break;
                try {
                    w.kept(name, 1);
                    w(std::format("execute in minecraft:{} run tp @e[tag=p] 3 100 3", level), 2);
                } catch (const std::exception& error) {
                    failures += std::string(error.what()) + "\n";
                    w.restore(clean);
                }
                w.step({w.run("kill @e[type=!player]")});
                for (int n = 0; n < 22; ++n) w.step();
            }
        }
        require(failures.empty(), failures);
        require(summoned > 0, std::format("{}: no successful summons before dimension transfers", w.bundle.id));
    });
}

CIRCUIT_TEST("fields of a summon are used or refused, never lost") {
    on_both([](World& w, bool) {
        const auto drops = [&](std::string_view kind, EntityKind type, std::string_view data) {
            const auto before = w.count(DimensionId::overworld, type);
            const auto state = w(std::format("summon {} 5.5 100 5.5 {{{}}}", kind, data));
            if (w.count(DimensionId::overworld, type) == before) return; // refused
            const auto& body = *std::ranges::find_last(state.overworld().entities, type, &Entity::kind).begin();
            require(body.position.y == 100., std::format("{} with {} stays in the air", kind, data));
        };
        drops("tnt", EntityKind::primed_tnt, "NoGravity:1b,fuse:80");
        drops("falling_block", EntityKind::falling_block, "NoGravity:1b,Time:1");
        w("summon pillager 5.5 100 5.5 {RaidId:1,Wave:1}");
        const auto last = w.strict->dump();
        for (const auto& e : last.overworld().entities)
            if (e.kind == EntityKind::pillager) require(!std::get<circuit::contracts::RaiderData>(e.mob().equipped().profile.data).raid, "no raid has this member");
    });
}

// The sky of a tick is computed before its functions and blocks run. What
// they do to the time or the weather counts from the next tick on.
CIRCUIT_TEST("a world saved after a command that changed the time keeps the sky of its last tick") {
    on_both([](World& w, bool) {
        constexpr BlockPos foot{8, 64, 8}, head{8, 64, 9};
        const auto half = [](const char* part) { return registry_block("red_bed", {{"facing", "south"}, {"part", part}}); };
        std::vector<CommandBody> room;
        for (int x = 5; x <= 11; ++x)
            for (int z = 6; z <= 11; ++z) room.emplace_back(place({x, 63, z}, blocks::stone()));
        room.push_back(place(foot, half("foot")));
        room.push_back(place(head, half("head")));
        room.push_back(PlayerMode{alice, 0});
        room.push_back(PlayerMove{alice, {6.5, 64, 8.5}, 0, 0, true});
        w.step(std::move(room));
        for (const bool night : {true, false}) {
            const auto label = night ? "night falls" : "day breaks";
            w.step({SetDayTime{night ? 1000 : 18000}});
            const auto state = w.step({w.run(night ? "time set 18000" : "time set 1000")});
            require(state.darkness == (night ? 0 : 11), std::format("{}: the sky does not know yet", label));
            const auto back = circuit::storage::decode_checkpoint(World::image(state, w.bundle.id));
            require(back && back->state == state, "the file keeps the sky");
            const auto opened = rt::strict_engine_factory()(w.bundle, 0, w.options, &back->state);
            const auto reference = circuit::oracle::oracle_engine_factory()(w.bundle, 0, w.options, &back->state);
            const std::vector<Command> click{{100000, PlayerUse{alice, 36, foot, Direction::up, Direction::south, Direction::south, false, true, 3, 3}}};
            w.strict->advance(click);
            w.oracle->advance(click);
            opened->advance(click);
            reference->advance(click);
            const auto now = w.strict->dump();
            require(now == w.oracle->dump(), "both engines agree");
            // By day the player gets up again in the same tick.
            require(std::ranges::any_of(w.strict->events(), [](const auto& e) {
                return e.kind == circuit::contracts::TraceKind::player_sleep && (e.c & circuit::contracts::sleep_event::entered);
            }) == !night, std::format("{}: the bed goes by the old sky", label));
            require(opened->dump() == now && reference->dump() == now && opened->events() == w.strict->events(),
                    std::format("{}: the opened world does the same", label));
            require(!now.darkness, "the next tick has caught up");
            w.restore(state);
            w.step();
        }
    });
}
} // namespace
