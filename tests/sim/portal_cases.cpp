// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <bit>
#include <memory>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;
constexpr auto east = Direction::east, south = Direction::south;
using Input = std::vector<CommandBody>;

struct Rectangle {
    Direction axis;
    int width = 2, height = 3;
    BlockPos start{15, 64, 15};
    BlockPos at(int i, int j) const { return start.relative(axis, i).relative(Direction::up, j); }

    Input make(BlockState rim = blocks::obsidian()) const {
        Input commands;
        for (int i = 0; i < width; ++i) {
            commands.push_back(place(at(i, -1), rim));
            commands.push_back(place(at(i, height), rim));
        }
        for (int j = 0; j < height; ++j) {
            commands.push_back(place(at(-1, j), rim));
            commands.push_back(place(at(width, j), rim));
        }
        return commands;
    }
    BlockState portal() const { return registry_block("nether_portal", {{"axis", axis == east ? "x" : "z"}}); }
};

struct Frames {
    const VersionBundle& bundle;
    DimensionId dim;
    Admissions admit;
    std::unique_ptr<rt::Engine> strict, oracle;

    Frames(const char* id, DimensionId d = surface, std::string_view rules = player_rules)
        : bundle(**BundleRegistry::select_for_replay(id, rules)), dim(d) {
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = circuit::entity::Uuid{3, 5};
        restore(state);
        step({ticket(1, {0, 0}, 2)});
    }

    void restore(const WorldDump& s) {
        strict = rt::strict_engine_factory()(bundle, 17, {}, &s);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &s);
        require(strict->dump() == oracle->dump(), "the engines load the same cells and pending ticks");
    }

    void step(Input bodies = {}) {
        auto commands = admit(std::move(bodies), [&](auto) { return dim; });
        strict->advance(commands);
        oracle->advance(commands);
        require(strict->trace() == oracle->trace() && strict->dump() == oracle->dump(), "ordered frame reactions");
        require(std::ranges::none_of(strict->trace(), [](const auto& e) { return e.kind == TraceKind::command_rejected; }),
                "all frame edits reached the loaded cells");
    }

    BlockState read(BlockPos p) const { return strict->block(dim, p).value(); }

    void plane(const Rectangle& f, BlockState expected) const {
        for (int i = 0; i < f.width; ++i)
            for (int j = 0; j < f.height; ++j)
                require(read(f.at(i, j)) == expected, "complete interior, including across the column edge");
    }

    void light(const Rectangle& f, int x = 0, int y = 0) {
        auto body = f.make();
        body.push_back(place(f.at(x, y), registry_block("fire")));
        step(std::move(body));
    }
};

CIRCUIT_TEST("fire lights a cornerless portal in the overworld and the Nether, including across columns") {
    for (auto id : releases)
        for (auto level : {surface, DimensionId::the_nether})
            for (auto axis : {east, south}) {
                Frames world(id, level);
                Rectangle f{axis};
                const auto placement_tick = world.strict->time();
                world.light(f, 1, 1);
                world.plane(f, f.portal());
                auto saved = world.strict->dump();
                const auto it = std::ranges::find(saved.levels, level, &LevelDump::dimension);
                require(it != saved.levels.end() && it->ticks.size() == 1, "the consumed fire left one scheduled tick");
                const auto tick = it->ticks.front().tick;
                require(tick.pos == f.at(1, 1) && tick.due >= placement_tick + 30 &&
                        tick.due <= placement_tick + 39 && tick.priority == 0,
                        "retain the usual fire delay at the point of ignition");
                world.restore(saved);
                world.step({place(f.at(1, 1).relative(axis == east ? south : east), blocks::stone())});
                world.plane(f, f.portal());
                world.step({place(f.at(-1, 1), blocks::air())});
                world.plane(f, blocks::air());
            }
}

CIRCUIT_TEST("the largest portal can ignite from its middle and loses both sides of a hole") {
    for (auto id : releases)
        for (auto axis : {east, south}) {
            Frames world(id);
            Rectangle f{axis, 21, 21};
            world.light(f, 10, 10);
            world.plane(f, f.portal());
            world.restore(world.strict->dump());
            world.step({place(f.at(11, 16), blocks::air())});
            world.plane(f, blocks::air());
        }
}

CIRCUIT_TEST("portal width and height bounds reject without losing the ordinary fire") {
    for (auto id : releases)
        for (const auto& f : {Rectangle{east, 1, 3}, Rectangle{south, 2, 2}, Rectangle{south, 22, 3}, Rectangle{east, 2, 22}}) {
            Frames world(id);
            world.light(f);
            require(world.read(f.start) == registry_block("fire"), "invalid dimensions leave a supported flame");
            require(world.read(f.at(0, 1)).is_air(), "no partial fill");
        }
}

CIRCUIT_TEST("completing the rim does not replay earlier fire placement and occupied openings cannot ignite") {
    for (auto id : releases) {
        Rectangle f{east};
        Frames world(id);
        auto input = f.make();
        input.push_back(place(f.at(-1, 1), blocks::air()));
        input.push_back(place(f.start, registry_block("fire")));
        input.push_back(place(f.at(-1, 1), blocks::obsidian()));
        world.step(std::move(input));
        require(world.read(f.start) == registry_block("fire"), "the fire has to be placed last");
        world.step({place(f.at(1, 1), blocks::stone()), place(f.start, blocks::air()), place(f.start, registry_block("fire"))});
        require(world.read(f.at(1, 1)) == blocks::stone() && world.read(f.start) == registry_block("fire"), "obstruction preserved");
        world.step({place(f.start, blocks::air()), place(f.at(1, 1), blocks::air()), place(f.at(1, 2), registry_block("soul_fire"))});
        world.plane(f, f.portal());
        world.step({place(f.at(0, f.height), blocks::air())});
        world.plane(f, blocks::air());
        auto crying = f.make(registry_block("crying_obsidian"));
        crying.push_back(place(f.start, registry_block("fire")));
        world.step(std::move(crying));
        require(world.read(f.start) == registry_block("fire"), "crying obsidian does not form the rim");
    }
}

CIRCUIT_TEST("an X portal wins at intersecting frames and survives an update to a corner") {
    for (auto id : releases)
        for (bool reverse : {false, true}) {
            Frames world(id);
            const Rectangle x{east}, z{south};
            auto bodies = reverse ? z.make() : x.make();
            append(bodies, reverse ? x.make() : z.make());
            bodies.push_back(place(x.at(-1, -1), blocks::obsidian()));
            bodies.push_back(place(x.start, registry_block("fire")));
            world.step(std::move(bodies));
            world.plane(x, x.portal());
            require(world.read(z.at(1, 1)).is_air(), "only one plane is filled");
            world.step({place(x.at(-1, -1), blocks::air())});
            world.plane(x, x.portal());
            world.step({place(x.at(1, -1), blocks::stone())});
            world.plane(x, blocks::air());
        }
}

CIRCUIT_TEST("the End and older rules keep ordinary fire on a complete frame") {
    for (auto id : releases) {
        const Rectangle f{south};
        for (bool legacy : {false, true}) {
            Frames world(id, legacy ? surface : DimensionId::the_end, legacy ? identity_rules : player_rules);
            world.light(f);
            require(world.read(f.start) == registry_block("fire") && world.read(f.at(1, 0)).is_air(), "no portal");
        }
    }
}

CIRCUIT_TEST("an old fire tick cannot consume the portal plane on restart") {
    for (auto id : releases) {
        Frames world(id);
        const Rectangle f{east};
        world.light(f);
        world.plane(f, f.portal());
        auto saved = world.strict->dump();
        require(saved.overworld().ticks.size() == 1, "one pending fire");
        auto until = saved.overworld().ticks.front().tick.due + 1;
        world.restore(saved);
        while (world.strict->time() < until) world.step();
        world.plane(f, f.portal());
        require(world.strict->dump().overworld().ticks.empty(), "no fire rescheduled at a portal");
    }
}

CIRCUIT_TEST("negative column boundaries, a missing floor and an upper corner hole") {
    for (auto id : releases)
        for (const auto& f : {Rectangle{east, 2, 3, {-1, 64, -1}}, Rectangle{south, 2, 3, {-17, 64, -17}}}) {
            Frames world(id);
            auto bodies = f.make();
            bodies.push_back(place(f.at(1, -1), blocks::air()));
            bodies.push_back(place(f.start, registry_block("fire")));
            world.step(std::move(bodies));
            require(world.read(f.start) == registry_block("fire"), "one missing floor block invalidates the rectangle");
            world.step({place(f.start, blocks::air()), place(f.at(1, -1), blocks::obsidian()),
                        place(f.at(1, 2), registry_block("fire"))});
            world.plane(f, f.portal());
            world.step({place(f.at(1, 2), blocks::air())});
            world.plane(f, blocks::air());
        }
}

// Both clients see the break effects before the section updates. Number
// cells along each row, starting at the lower end of the positive axis.
CIRCUIT_TEST("each rim break reports the original portal state and ordered cells of the opening") {
    struct Break {
        int i, j;
        std::array<int, 6> cells;
    };
    constexpr Break observations[]{
        {-1, 0, {0, 1, 3, 2, 4, 5}}, {-1, 1, {2, 3, 1, 0, 5, 4}}, {-1, 2, {4, 5, 3, 2, 0, 1}},
        { 2, 0, {1, 0, 2, 3, 5, 4}}, { 2, 1, {3, 2, 0, 1, 4, 5}}, { 2, 2, {5, 4, 2, 3, 1, 0}},
        {0, -1, {0, 1, 3, 2, 4, 5}}, {1, -1, {1, 0, 2, 3, 5, 4}},
        {0,  3, {4, 5, 3, 2, 0, 1}}, {1,  3, {5, 4, 2, 3, 1, 0}},
    };
    for (auto id : releases)
        for (auto axis : {east, south}) {
            Frames world(id);
            const Rectangle f{axis};
            for (const auto& r : observations) {
                world.light(f);
                world.plane(f, f.portal());
                const auto effect = [](const auto& e) { return e.kind == TraceKind::level_event; };
                require(std::ranges::none_of(world.strict->trace(), effect), "no break effects during creation");
                world.step({place(f.at(r.i, r.j), blocks::air())});
                world.plane(f, blocks::air());
                std::size_t n = 0;
                for (const auto& e : world.strict->trace()) {
                    if (!effect(e)) continue;
                    require(n < r.cells.size(), "no repeated effects");
                    const int k = r.cells[n++];
                    require(e.pos == f.at(k % 2, k / 2) && e.a == 2001 && e.b == f.portal().raw(),
                            "break effect identifies the portal block before it disappeared");
                }
                require(n == r.cells.size(), "one effect per cell of the opening");
            }
        }
}

CIRCUIT_TEST("flint and charges can ignite an elevated side only on a full frame under player rules") {
    constexpr PlayerKey player{11, 17};
    for (const auto id : releases)
        for (auto axis : {east, south})
            for (auto item : {items::flint_and_steel, items::fire_charge})
                for (bool reverse : {false, true}) {
                    const Rectangle f{axis};
                    auto face = reverse ? opposite(axis) : axis;
                    auto pos = f.at(reverse ? 2 : -1, 1);
                    const auto use = PlayerUse{player, 36, pos, face, face, face, false, true, 3, 3};
                    for (bool legacy : {false, true}) {
                        Frames world(id, surface, legacy ? identity_rules : player_rules);
                        auto held = [&] {
                            const auto saved = world.strict->dump();
                            const auto it = std::ranges::find(saved.players, player, &PlayerInventory::player);
                            require(it != saved.players.end(), "player inventory exists");
                            return it->slots[36];
                        };
                        auto body = f.make();
                        const auto other = f.at(reverse ? -1 : 2, 2);
                        body.emplace_back(place(other, blocks::air()));
                        const ItemStack initial{item, static_cast<std::uint8_t>(item == items::fire_charge ? 2 : 1)};
                        if (!legacy) {
                            body.emplace_back(PlayerPresence{player, {15.5, 64, 14.5}});
                            body.emplace_back(PlayerMode{player, 0});
                        }
                        body.emplace_back(SetPlayerSlot{player, 36, initial});
                        world.step(std::move(body));
                        world.step({use});
                        world.plane(f, blocks::air());
                        require(held() == initial, "invalid elevated ignition costs nothing");
                        world.step({place(other, blocks::obsidian())});
                        world.step({use});
                        world.plane(f, legacy ? blocks::air() : f.portal());
                        if (legacy) require(held() == initial, "replaying the legacy rule leaves the tool alone");
                        else require(held() == ItemStack{item, 1, static_cast<std::uint16_t>(item == items::flint_and_steel)},
                                     "one charge consumed or one durability spent");
                    }
                }
}

CIRCUIT_TEST("flint and steel counts successful ignition even on its last use") {
    constexpr PlayerKey player{11, 17};
    constexpr BlockPos pos{0, 63, 0};
    constexpr auto target = pos.relative(Direction::up);
    const auto use = PlayerUse{player, 36, pos, Direction::up, south, south, false, true, 3, 3};
    for (const auto id : releases) {
        Frames world(id, surface, portal_rules);
        world.step({PlayerPresence{player, {0.5, 64, 2.5}}, PlayerMode{player, 0},
                    place(pos, blocks::stone()), place(target, blocks::stone()),
                    SetPlayerSlot{player, 36, {items::flint_and_steel, 1}}, use});
        const auto check = [&](int used, int broken, ItemStack held) {
            const auto inv = world.strict->player(player);
            require(inv && inv->slots[36] == held &&
                    inv->statistics.get(StatisticKind::used, "minecraft:flint_and_steel") == used &&
                    inv->statistics.get(StatisticKind::broken, "minecraft:flint_and_steel") == broken,
                    "only successful ignition counts and only the final use breaks the tool");
        };
        check(0, 0, {items::flint_and_steel, 1});
        world.step({place(target, blocks::air()), use});
        check(1, 0, {items::flint_and_steel, 1, 1});
        world.step({place(target, blocks::air()), SetPlayerSlot{player, 36, {items::flint_and_steel, 1, 63}}, use});
        check(2, 1, {});
    }
}

CIRCUIT_TEST("only an accepted ignition sounds at the target and fire charges also reach their users") {
    constexpr PlayerKey player{11, 17};
    constexpr BlockPos pos{0, 63, 0};
    constexpr auto target = pos.relative(Direction::up);
    for (const auto id : releases)
        for (auto item : {items::flint_and_steel, items::fire_charge})
            for (bool legacy : {false, true}) {
                Frames world(id, surface, legacy ? identity_rules : player_rules);
                Input body;
                if (!legacy) {
                    body.emplace_back(PlayerPresence{player, {0.5, 64, -1.5}});
                    body.emplace_back(PlayerMode{player, 0});
                }
                body.emplace_back(place(pos, blocks::stone()));
                body.emplace_back(place(target, blocks::stone()));
                body.emplace_back(SetPlayerSlot{player, 36, {item, 1}});
                world.step(std::move(body));
                const auto use = PlayerUse{player, 36, pos, Direction::up, south, south, false, true, 3, 3};
                const auto sound = [](const auto& e) { return e.kind == TraceKind::sound_played; };
                world.step({use});
                require(std::ranges::none_of(world.strict->trace(), sound), "occupied cell stays silent");
                world.step({place(target, blocks::air()), use});
                const bool charge = item == items::fire_charge;
                const auto& trace = world.strict->trace();
                require(std::ranges::count_if(trace, sound) == (legacy && charge ? 0 : 1), "one sound for a valid use");
                if (legacy && charge) continue;
                const auto& e = *std::ranges::find_if(trace, sound);
                const auto skip = charge ? PlayerKey{} : player;
                const auto kind = charge ? SoundEvent::fire_charge_use : SoundEvent::flint_and_steel_use;
                require(e.pos == target && e.b == skip.hi && e.c == skip.lo &&
                        static_cast<std::uint32_t>(e.a) == static_cast<std::uint32_t>(kind), "sound location and audience");
                const auto bits = static_cast<std::uint32_t>(e.a >> 32);
                const float pitch = bits == 0 ? 1.0f : std::bit_cast<float>(bits);
                require(pitch >= 0.8f && pitch <= 1.2f, "pitch range");
            }
}

CIRCUIT_TEST("a ceiling click lights either plane and respects obstructions away from the hit") {
    constexpr PlayerKey player{12, 17};
    for (auto id : releases)
        for (auto axis : {east, south})
            for (auto item : {items::flint_and_steel, items::fire_charge}) {
                const Rectangle f{axis};
                Frames world(id);
                const auto use = PlayerUse{player, 36, f.at(1, 3), Direction::down, south, Direction::down, false, true, 3, 3};
                auto body = f.make();
                body.emplace_back(place(f.at(0, 1), blocks::stone()));
                body.emplace_back(PlayerPresence{player, {15.5, 64, 14.5}});
                body.emplace_back(PlayerMode{player, 0});
                body.emplace_back(SetPlayerSlot{player, 36, {item, 1}});
                world.step(std::move(body));
                world.step({use});
                require(world.read(f.at(1, 2)).is_air(), "obstructed frame");
                world.step({place(f.at(0, 1), blocks::air()), use});
                world.plane(f, f.portal());
            }
}

CIRCUIT_TEST("a hidden column cannot complete a portal frame and does not receive deferred edits") {
    for (const auto id : releases)
        for (auto axis : {east, south}) {
            Frames world(id);
            const Rectangle f{axis};
            world.step(f.make());
            // The level-31 ticket still keeps a two-column border loaded.
            world.step({RemoveTicket{1}, ticket(2, axis == east ? ChunkPos{-2, 0} : ChunkPos{0, -2}, 0)});
            require(!world.strict->block(surface, f.at(1, 0)), "far side is unloaded");
            world.step({place(f.start, registry_block("fire"))});
            require(world.read(f.start) == registry_block("fire"), "near side cannot verify the hidden rim");
            world.step({ticket(3, {0, 0}, 2)});
            require(world.read(f.at(1, 0)).is_air(), "no speculative change to the far side");
            world.step({place(f.start, blocks::air()), place(f.start, registry_block("fire"))});
            world.plane(f, f.portal());
        }
}

constexpr PlayerKey traveler{75, 23}, observer{75, 24};
constexpr auto nether = DimensionId::the_nether, finale = DimensionId::the_end;
constexpr Vec3 first_door{8.5, 64, 0.5}, exit_door{1.5, 64, 0.5};

CIRCUIT_TEST("Nether lava schedules ten ticks and loses one level in the v15 channel") {
    constexpr BlockPos start{5, 66, 5};
    for (auto id : releases) {
        for (int mode = 0; mode < 3; ++mode) {
            const bool hot = mode == 0;
            Frames world(id, mode == 1 ? surface : nether, mode == 2 ? player_rules : portal_rules);
            Input input;
            for (int x = -1; x <= 9; ++x) {
                const auto p = start.relative(east, x);
                input.push_back(place(p.relative(Direction::down), blocks::stone()));
                input.push_back(place(p.relative(Direction::north), blocks::stone()));
                input.push_back(place(p.relative(Direction::south), blocks::stone()));
            }
            input.push_back(place(start.relative(Direction::west), blocks::stone()));
            input.push_back(place(start, lava_source()));
            // The command reads the clock before the tick, so its delay ends
            // one tick earlier than counted from the tick it is applied in.
            const auto due = world.strict->time() + (hot ? 10 : 30);
            world.step(std::move(input));
            const auto checkpoint = world.strict->dump();
            world.restore(checkpoint);
            while (world.strict->time() + 1 < due) world.step();
            const auto at = start.relative(east);
            require(world.read(at).is_air(), "pending source survived checkpoint");
            world.step();
            require(world.read(at) == registry_block("lava", {{"level", hot ? "1" : "2"}}) &&
                    world.read(at.relative(east)).is_air(), "only the first horizontal cell");
        }
    }
}

PlayerAvatar traveler_at(const Frames& w, DimensionId level, bool present = true) {
    const auto s = w.strict->dump();
    const auto p = std::ranges::find(s.players, traveler, &PlayerInventory::player);
    require(p != s.players.end() && p->avatar && p->avatar->dimension == level, "one durable owner in the expected level");
    for (auto d : level_order) {
        const auto& peers = s.level(d).presences;
        const auto it = std::ranges::find(peers, traveler, &Presence::player);
        require((it != peers.end()) == (present && level == d), "exactly the intended active projection");
        if (it != peers.end()) require(it->position == p->avatar->position, "presence follows the landing");
    }
    return *p->avatar;
}

void doors(Frames& w, Direction dest = east) {
    w.light(Rectangle{east, 2, 3, {8, 64, 0}});
    w.dim = nether;
    w.step({ticket(700, {}, 1)});
    w.light(Rectangle{dest, 2, 3, {1, 64, 0}});
    w.dim = surface;
}

CIRCUIT_TEST("players consume the previous gate contact once, refresh only their own cooldown and close the source menu") {
    constexpr BlockPos box{5, 64, 1};
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        doors(w);
        w.dim = nether;
        w.step({place(box, blocks::chest()), PlayerPresence{observer, {4.5, 64, 1.5}},
                PlayerUse{observer, 36, box, east, east, east, false, false, 3, 3}});
        w.dim = surface;
        w.step({place(box, blocks::chest()), PlayerPresence{traveler, first_door},
                PlayerMove{traveler, first_door, 10, 8}, PlayerUse{traveler, 36, box, east, east, east, false, false, 3, 3}});
        require(traveler_at(w, surface).portal.nether_entry == BlockPos{8, 64, 0}, "contact waits one turn");
        auto saved = w.strict->dump();
        auto& inv = *std::ranges::find(saved.players, traveler, &PlayerInventory::player);
        require(inv.viewing == box, "source chest open");
        inv.cursor = {items::coal, 12};
        w.restore(saved);
        w.step();
        auto a = traveler_at(w, nether);
        require(a.position == exit_door && a.portal.cooldown == 10 && a.yaw == 10 && a.pitch == 8,
                "creative in two turns, same offset and look, no extra tick in destination");
        const auto now = w.strict->dump();
        const auto& after = *std::ranges::find(now.players, traveler, &PlayerInventory::player);
        require(!after.viewing && after.cursor.empty() && after.slots[36] == ItemStack{items::coal, 12},
                "carried items return to the departing player");
        const auto viewers = [&](DimensionId d) {
            const auto& all = now.level(d).block_entities;
            const auto it = std::ranges::find_if(all, [&](const auto& b) { return b.first == box; });
            require(it != all.end(), "chest remains");
            return it->second.viewers;
        };
        require(viewers(surface).empty() && viewers(nether) == std::vector<PlayerKey>{observer},
                "viewer count closes before changing the world");
        w.dim = nether;
        w.step();
        require(traveler_at(w, nether).portal.cooldown == 10, "staying in the gate refreshes cooldown");
        w.step({PlayerPresence{traveler, {1.5, 64, 2.5}}});
        for (int i = 0; i < 5; ++i) w.step();
        require(traveler_at(w, nether).portal.cooldown == 4, "six turns away");
        w.step({PlayerPresence{traveler, exit_door}});
        require(traveler_at(w, nether).portal.cooldown == 10, "early return extends cooldown");
        w.step({PlayerPresence{traveler, {1.5, 64, 2.5}}});
        for (int i = 0; i < 9; ++i) w.step();
        w.step({PlayerPresence{traveler, exit_door}, PlayerMode{traveler, 0}, SetGameRule{"playersNetherPortalDefaultDelay", 4}});
        for (int i = 1; i <= 4; ++i) {
            w.step();
            require(traveler_at(w, nether).portal.charge == i, "survival charge advances once per turn");
        }
        w.step();
        a = traveler_at(w, surface);
        require(a.position == first_door && a.portal.cooldown == 10, "return activates the earlier level exactly once");
    }
}

CIRCUIT_TEST("portal charge decays by four, axis changes turn the player, spectators and earlier rules stay put") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        doors(w, south);
        w.step({SetGameRule{"playersNetherPortalDefaultDelay", 15}, PlayerPresence{traveler, first_door},
                PlayerMode{traveler, 0}, PlayerMove{traveler, first_door, 10, 8}});
        for (int i = 1; i < 12; ++i) w.step();
        w.step({PlayerPresence{traveler, {8.5, 64, 2.5}}});
        w.step();
        require(traveler_at(w, surface).portal.charge == 8, "the departure consumes one final contact");
        w.restore(w.strict->dump());
        w.step({PlayerPresence{traveler, {9.5, 64, 0.5}}});
        require(traveler_at(w, surface).portal.charge == 4, "reentry still pays for the second missing contact");
        for (int i = 1; i < 12; ++i) w.step();
        require(traveler_at(w, surface).portal.charge == 15, "delay reached before transfer");
        w.step();
        const auto p = traveler_at(w, nether);
        require(p.position == Vec3{1.5, 64, 1.5} && p.yaw == 100 && p.pitch == 8, "offset and rotation across axes");
        for (auto rule : {player_rules, portal_rules}) {
            Frames control(id, surface, rule);
            control.light(Rectangle{east, 2, 3, {8, 64, 0}});
            control.step({PlayerPresence{traveler, first_door, rule == portal_rules}});
            control.step();
            require(!traveler_at(control, surface).has_travel_data(), "no travel in legacy or spectator mode");
        }
    }
}

CIRCUIT_TEST("the End platform puts players one block above obsidian and only the first return waits for credits") {
    constexpr Vec3 entry{2.5, 64, 2.5}, returning{98.5, 63, 5.5};
    constexpr BlockPos origin{2, 64, 2}, end_exit{98, 63, 5};
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        const auto gate = registry_block("end_portal");
        w.step({SetGameRule{"spawnRadius", 0}, place({0, 63, 0}, blocks::stone()), place(origin, gate),
                PlayerPresence{traveler, entry}, PlayerMove{traveler, entry, 32, 14},
                SetPlayerSlot{traveler, 36, {items::coal, 7}}});
        require(traveler_at(w, surface).portal.end_entry, "End contact is pending");
        for (bool again : {false, true}) {
            w.step();
            const auto p = traveler_at(w, finale);
            require(p.position == Vec3{100.5, 49, .5} && p.yaw == 90 && p.pitch == 14 && p.portal.cooldown == 10,
                    "player landing differs from a dropped item");
            w.dim = finale;
            require(w.read({100, 48, 0}) == blocks::obsidian(), "arrival platform rebuilt");
            for (int i = 0; i < 10; ++i) w.step();
            w.step({place(end_exit, gate), PlayerPresence{traveler, returning}});
            w.step();
            w.dim = surface;
            if (!again) {
                require(traveler_at(w, finale, false).awaiting_credits, "no active body during the credits");
                w.restore(w.strict->dump());
                w.step();
                require(traveler_at(w, finale, false).awaiting_credits, "reopening does not skip credits");
                w.step({PlayerRespawn{traveler, {.5, 64, .5}}});
            }
            const auto a = traveler_at(w, surface);
            require(a.seen_credits && !a.awaiting_credits && a.portal.cooldown == (again ? 10 : 0) &&
                    a.position == Vec3{.5, 64, .5} && a.yaw == 0 && a.pitch == 0, "return and saved progress");
            require(w.strict->dump().players.front().slots[36] == ItemStack{items::coal, 7}, "the trip preserves inventory");
            if (!again) w.step({PlayerPresence{traveler, entry}, PlayerMove{traveler, entry, 32, 14}});
        }
    }
}

CIRCUIT_TEST("death cancels pending player travel and retains the source world after respawn") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        doors(w);
        w.dim = nether;
        w.step({PlayerPresence{traveler, exit_door}, SetGameRule{"keepInventory", 1}});
        w.step({PlayerHurt{traveler, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto dead = traveler_at(w, nether, false);
        require(dead.living.dead && !dead.portal.active() && dead.last_death == DeathLocation{nether, {1, 64, 0}},
                "death wins over pending teleport even with keepInventory");
        w.dim = surface;
        w.step({PlayerRespawn{traveler, {2.5, 67, 2.5}}});
        require(traveler_at(w, surface).last_death == dead.last_death, "death location survives a fresh life");
    }
}

CIRCUIT_TEST("a player can set an independent point across dimensions, then lose it when a block obstructs it") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        const Vec3 home{0.5, 65, 0.5};
        const PlayerHurt kill{traveler, 1000, static_cast<std::uint8_t>(Harm::kill)};
        const BlockPos target{2, 80, 2};
        w.step({PlayerPresence{traveler, home}, SetGameRule{"keepInventory", 1}});
        w.dim = nether;
        w.step({ticket(2, {0, 0}, 1), SetPlayerSpawn{traveler, target, -170}});
        require(traveler_at(w, surface).position == home, "setting a point does not relocate its owner");
        w.dim = surface;
        w.step({kill});
        w.restore(w.strict->dump());
        w.dim = nether;
        w.step({PlayerRespawn{traveler, home}});
        const auto a = traveler_at(w, nether);
        require(a.position == Vec3{2.5, 80.1, 2.5} && a.yaw == -170 && !a.pitch && a.respawn &&
                a.respawn->forced && a.last_death == DeathLocation{surface, {0, 65, 0}}, "natural air with no floor");
        w.step({kill, place(target, blocks::stone()), PlayerRespawn{traveler, home}});
        const auto fallback = traveler_at(w, surface);
        require(!fallback.respawn && fallback.position == home && fallback.last_death == DeathLocation{nether, target},
                "blocked point falls back to the overworld exactly once");
        w.dim = surface;
        w.step({SetPlayerSpawn{traveler, {-7, 350, 3}, -55}, kill, PlayerRespawn{traveler, home}});
        const auto far = traveler_at(w, surface);
        require(far.respawn && far.position == Vec3{-6.5, 350.1, 3.5} && far.yaw == -55, "outside build height");
    }
}

CIRCUIT_TEST("a daytime bed click binds its head and repeated clicks keep only the daytime response") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        const Vec3 feet{6.5, -60, 8.5};
        const BlockPos foot{8, -60, 8}, head{8, -60, 9};
        const auto use = [&](BlockPos p) { return PlayerUse{traveler, 36, p, Direction::up, south, south, false, true, 3, 3}; };
        const auto note = [&](std::uint64_t reason) {
            unsigned found{};
            for (const auto& e : w.strict->events()) {
                if (e.kind != TraceKind::player_spawn_block) continue;
                require(e.pos == head && e.a == traveler.hi && e.b == traveler.lo && e.c == reason, "bed use feedback");
                ++found;
            }
            require(found == 1, "one feedback record per click");
        };
        Input floor;
        for (int x = 5; x <= 11; ++x)
            for (int z = 6; z <= 11; ++z) floor.emplace_back(place({x, -61, z}, blocks::stone()));
        w.step(std::move(floor));
        w.step({place(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
                place(head, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}})),
                PlayerPresence{traveler, feet}, PlayerMode{traveler, 0}, PlayerMove{traveler, feet, 35, 0, true},
                SetGameRule{"keepInventory", 1}, use(foot)});
        const auto point = RespawnPoint{surface, head, 35, false};
        require(traveler_at(w, surface).respawn == point, "foot resolves the head");
        note(spawn_feedback::changed | spawn_feedback::daylight);
        w.step({use(head)});
        note(spawn_feedback::daylight);
        w.restore(w.strict->dump());
        const PlayerHurt kill{traveler, 1000, static_cast<std::uint8_t>(Harm::kill)};
        w.step({kill, PlayerRespawn{traveler, feet}});
        auto a = traveler_at(w, surface);
        require(a.position == Vec3{9.5, -60, 9.5} && a.yaw == 89.99999237060547f && a.respawn == point,
                "east side of a south facing bed");
        w.step({kill, place({9, -60, 9}, blocks::stone()), PlayerRespawn{traveler, feet}});
        a = traveler_at(w, surface);
        require(a.position == Vec3{9.5, -60, 8.5} && a.yaw == 45.000003814697266f, "step toward the foot");
        w.step({kill, place(head, blocks::air()), PlayerRespawn{traveler, feet}});
        a = traveler_at(w, surface);
        require(!a.respawn && a.position == feet, "a removed head clears the point");
    }
}

CIRCUIT_TEST("a charged anchor consumes one charge per death and uses the nearest open side in observed order") {
    for (auto id : releases) {
        Frames w(id, nether, portal_rules);
        const BlockPos target{8, 81, 8};
        const Vec3 home{.5, 64, .5}, feet{6.5, 81, 8.5};
        const PlayerHurt kill{traveler, 1000, static_cast<std::uint8_t>(Harm::kill)};
        const PlayerUse use{traveler, 36, target, Direction::up, south, south, false, true, 3, 3};
        Input floor;
        for (int x = 5; x <= 11; ++x)
            for (int z = 6; z <= 11; ++z) floor.emplace_back(place({x, 80, z}, blocks::stone()));
        w.step(std::move(floor));
        const auto anchor = [](int n) { return registry_block("respawn_anchor", {{"charges", std::to_string(n)}}); };
        w.step({place(target, anchor(0)), PlayerPresence{traveler, feet}, PlayerMode{traveler, 0},
                SetGameRule{"keepInventory", 1}, SetPlayerSlot{traveler, 36, {items::glowstone, 3}}, use, use, use});
        require(w.read(target) == anchor(3) && w.strict->player(traveler)->slots[36].empty() &&
                !traveler_at(w, nether).respawn, "charging is distinct from binding");
        w.step({use, use});
        require(traveler_at(w, nether).respawn == RespawnPoint{nether, target, 0, false}, "anchor binding");
        const auto feedback = [](const auto& e) { return e.kind == TraceKind::player_spawn_block; };
        require(std::ranges::count_if(w.strict->events(), feedback) == 1, "repeat is silent");
        w.step({kill});
        w.restore(w.strict->dump());
        w.step({PlayerRespawn{traveler, home}});
        require(w.read(target) == anchor(2) && traveler_at(w, nether).position == Vec3{8.5, 81, 7.5},
                "first death after reloading consumes one charge");
        w.step({kill, place({8, 81, 7}, blocks::stone()), PlayerRespawn{traveler, home}});
        require(w.read(target) == anchor(1) && traveler_at(w, nether).position == Vec3{7.5, 81, 8.5},
                "west side when north is blocked");
        w.step({kill, PlayerRespawn{traveler, home}});
        require(w.read(target) == anchor(0) && traveler_at(w, nether).respawn.has_value(), "last valid use");
        w.step({kill, PlayerRespawn{traveler, home}});
        const auto result = traveler_at(w, surface);
        require(result.position == home && !result.respawn, "next attempt clears the exhausted point");
    }
}


CIRCUIT_TEST("End exits keep personal points, consume no charge, and fall back once if the destination disappeared") {
    constexpr BlockPos origin{2, 64, 2}, point{8, 81, 8};
    constexpr Vec3 home{.5, 64, .5};
    const auto gate = registry_block("end_portal");
    const auto charged = registry_block("respawn_anchor", {{"charges", "1"}});
    for (auto id : releases) {
        for (const bool seen : {false, true}) {
            for (const int target : {0, 1, 2}) {
                Frames w(id, surface, portal_rules);
                w.step({SetGameRule{"spawnRadius", 0}, place({0, 63, 0}, blocks::stone())});
                w.dim = nether;
                w.step({ticket(2, {0, 0}, 1)});
                w.step({place({8, 80, 7}, blocks::stone()), place(point, target == 0 ? charged : blocks::air())});
                w.dim = finale;
                w.step({ticket(3, {0, 0}, 1)});
                w.step({PlayerPresence{traveler, {2.5, 64, 2.5}}, place(origin, gate),
                        SetPlayerSlot{traveler, 36, {items::coal, 2}}});
                auto s = w.strict->dump();
                auto& a = s.players.front().avatar.value();
                require(a.portal.end_entry, "exit pending before save");
                a.seen_credits = seen;
                const RespawnPoint spawn{target == 2 ? finale : nether, point, 60, target == 2};
                a.respawn = spawn;
                w.restore(s);
                w.step();
                if (!seen) {
                    require(traveler_at(w, finale, false).awaiting_credits, "credits precede the landing");
                    w.restore(w.strict->dump());
                    w.dim = spawn.dimension;
                    w.step({PlayerRespawn{traveler, home}});
                }
                const auto result = traveler_at(w, target == 1 ? surface : spawn.dimension);
                require(result.seen_credits && !result.awaiting_credits && result.portal.cooldown == (seen ? 10 : 0),
                        "the exit cannot repeat");
                require(w.strict->dump().players.front().slots[36] == ItemStack{items::coal, 2}, "inventory retained");
                if (target == 1) {
                    require(result.position == home && !result.respawn, "missing anchor uses the world spawn");
                } else if (target == 2) {
                    require(result.position == Vec3{8.5, 81.1, 8.5} && result.respawn == spawn && result.yaw == 60,
                            "an End point takes priority over the arrival platform");
                } else {
                    require(result.position == Vec3{8.5, 81, 7.5} && result.respawn == spawn &&
                            w.strict->block(nether, point) == charged, "a living return uses no charge");
                }
            }
        }
    }
}


constexpr BlockPos foot_at{8, -60, 8}, pillow_at{8, -60, 9};
constexpr Vec3 before_bed{6.5, -60, 8.5}, in_bed{8.5, -59.3125, 9.5}, out_of_bed{9.5, -60, 9.5};
constexpr PlayerUse touch_bed{traveler, 36, foot_at, Direction::up, south, south, false, true, 3, 3};

BlockState bed_part(bool head, bool occupied) {
    return registry_block("red_bed", {{"facing", "south"}, {"part", head ? "head" : "foot"},
                                      {"occupied", occupied ? "true" : "false"}});
}

void bedroom(Frames& w, int clock, int percent, bool spectator = false) {
    Input commands{SetGameRule{"doDaylightCycle", 0}, SetGameRule{"doWeatherCycle", 0}, SetDayTime{clock},
                   SetGameRule{"playersSleepingPercentage", percent}};
    for (int x = 5; x <= 11; ++x)
        for (int z = 6; z <= 11; ++z) commands.push_back(place({x, -61, z}, blocks::stone()));
    w.step(std::move(commands));
    w.step({place(foot_at, bed_part(false, false)), place(pillow_at, bed_part(true, false)),
            PlayerPresence{observer, {13.5, -60, 6.5}, spectator}, PlayerPresence{traveler, before_bed},
            PlayerMode{traveler, 0}, PlayerMove{traveler, before_bed, 35, 0, true}});
}

CIRCUIT_TEST("an End portal above the pillow cannot leave a sleeper with a pending trip") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        bedroom(w, 18000, 100);
        w.step({touch_bed});
        const auto gate = registry_block("end_portal");
        w.step({place(pillow_at.relative(Direction::up, 2), gate)});
        const auto a = traveler_at(w, surface);
        require(a.sleeping_at == pillow_at && !a.portal.end_entry, "sleep and portal entry are mutually exclusive");
        w.restore(w.strict->dump());
        w.step({PlayerWake{traveler}});
        require(traveler_at(w, surface).position == out_of_bed, "the restored player wakes in the bedroom");
        w.step({place(block_of(out_of_bed), gate)});
        require(traveler_at(w, surface).portal.end_entry, "standing contact works after waking");
    }
}

CIRCUIT_TEST("night begins between 12541 and 12542 and leaving by hand restores a standing player") {
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        bedroom(w, 12541, 100);
        w.step({touch_bed});
        require(!traveler_at(w, surface).has_sleep_data() && w.read(foot_at) == bed_part(false, false),
                "daytime only sets the point");
        w.step({SetDayTime{12542}});
        w.step({touch_bed});
        const auto a = traveler_at(w, surface);
        require(a.sleeping_at == pillow_at && a.position == in_bed && a.sleep_timer == 1 &&
                w.read(pillow_at) == bed_part(true, true) && w.read(foot_at) == bed_part(false, true),
                "both halves are occupied on the first sleeping tick");
        const auto notice = [&](std::uint64_t status) {
            return std::ranges::any_of(w.strict->events(), [status](const auto& e) {
                return e.kind == TraceKind::player_sleep && e.pos == pillow_at &&
                       e.a == traveler.hi && e.b == traveler.lo && e.c == status;
            });
        };
        require(notice(sleep_event::entered | (2ULL << 32) | 1), "one of two players sleeping");
        w.restore(w.strict->dump());
        w.step({PlayerWake{traveler}});
        const auto b = traveler_at(w, surface);
        require(b.sleep_timer == 101 && !b.sleeping_at && b.position == out_of_bed &&
                b.yaw == 89.99999237060547f && b.respawn == a.respawn && notice(2ULL << 32),
                "post-sleep timer and exit bearing");
        require(w.read(pillow_at) == bed_part(true, false) && w.read(foot_at) == bed_part(false, false),
                "both halves released");
        for (int i = 0; i < 9; ++i) w.step();
        require(!traveler_at(w, surface).has_sleep_data(), "the wake timer disappears at 110");
        w.step({touch_bed});
        w.step({place(pillow_at, blocks::air())});
        const auto missing = traveler_at(w, surface);
        require(!missing.has_sleep_data() && missing.position == in_bed,
                "a missing pillow wakes immediately without an invented landing");
    }
}

CIRCUIT_TEST("a player who lies down from a boat or a minecart leaves it") {
    for (auto id : releases) for (auto kind : {EntityKind::boat, EntityKind::minecart}) {
        Frames w(id, surface, portal_rules);
        bedroom(w, 18000, 100);
        auto state = w.strict->dump();
        auto& hull = state.level(surface).entities.emplace_back(kind);
        hull.position = before_bed;
        hull.assign_spawn_id({state.next_entity_id++});
        hull.uuid = {21, hull.id.value};
        const auto carrier = hull.id;
        w.restore(state);
        w.step({PlayerBoat{traveler, carrier, PlayerBoat::Action::board}});
        w.step();
        const auto aboard = w.strict->dump();
        require(traveler_at(w, surface).vehicle == carrier, "aboard");
        w.step({PlayerBoat{traveler, carrier, PlayerBoat::Action::leave}});
        const auto shore = traveler_at(w, surface).position;
        w.restore(aboard);
        w.step({touch_bed});
        w.step();
        const auto a = traveler_at(w, surface);
        const auto night = w.strict->dump();
        const auto& left = *std::ranges::find(night.overworld().entities, carrier, &Entity::id);
        require(a.sleeping_at == pillow_at && !a.vehicle.value && !left.vehicle_ride().read().seats[0].occupied(),
                "asleep and no longer aboard");
        // The official 1.21.4 server puts the sleeper into the bed, 1.21.8 beside the vehicle.
        require(a.position == (w.bundle.protocol == 772 ? shore : in_bed), "where the sleeper lies");
        w.restore(w.strict->dump());
        w.step({PlayerWake{traveler}});
        const auto b = traveler_at(w, surface);
        require(!b.sleeping_at && !b.vehicle.value && b.position == out_of_bed, "up again beside the bed");
    }
}

CIRCUIT_TEST("only deeply sleeping players can advance the day and a fixed clock can still wake them") {
    for (auto id : releases) {
        for (int mode = 0; mode != 4; ++mode) {
            Frames w(id, surface, portal_rules);
            const int percent = mode < 2 ? 50 : 100;
            bedroom(w, 18000, percent, mode == 2);
            if (mode == 1) w.step({SetGameRule{"doDaylightCycle", 1}, SetGameRule{"doWeatherCycle", 1},
                                   SetWeather{WeatherKind::rain, 200}});
            w.step({touch_bed});
            for (int i = 1; i < 100; ++i) w.step();
            const auto a = traveler_at(w, surface);
            require(a.sleeping_at == pillow_at && a.sleep_timer == 100, "hundredth tick still asleep");
            w.restore(w.strict->dump());
            w.step();
            if (mode == 3) {
                require(traveler_at(w, surface).sleep_timer == 100 && w.strict->dump().day_time == 18000,
                        "one of two active players cannot skip at 100 percent");
                w.step({PlayerPresence{observer, {}, false, false}});
            }
            const auto b = traveler_at(w, surface);
            require(!b.sleeping_at && b.sleep_timer == 101 && b.position == out_of_bed,
                    "waking occurs on the following turn");
            require(w.strict->dump().day_time == (mode == 1 ? 24001 : 18000) && !w.strict->dump().weather.raining,
                    "daylight and weather follow their own rules");
        }
    }
}

CIRCUIT_TEST("a logout or a lethal hit releases a bed independently of inventory handling") {
    for (auto id : releases) {
        for (bool leaving : {false, true}) {
            Frames w(id, surface, portal_rules);
            bedroom(w, 18000, 100);
            w.step({SetGameRule{"keepInventory", 1}, touch_bed});
            if (leaving) w.step({PlayerPresence{traveler, {}, false, false}});
            else w.step({PlayerHurt{traveler, 1000, static_cast<std::uint8_t>(Harm::kill)}});
            auto a = traveler_at(w, surface, false);
            require(!a.has_sleep_data() && a.living.dead != leaving && w.read(pillow_at) == bed_part(true, false) &&
                    w.read(foot_at) == bed_part(false, false), "no stale occupancy or inactive sleeper");
            w.restore(w.strict->dump());
        }
    }
}

CIRCUIT_TEST("a misplaced anchor scales hurt by difficulty and reports each player's impulse independently") {
    constexpr auto point = BlockPos{8, -60, 8};
    constexpr Vec3 feet{11.5, -60, 8.5};
    constexpr PlayerKey ghost{75, 25}, remote{75, 26};
    for (const auto* id : releases) {
        for (int trial = 0; trial <= 4; ++trial) {
            const auto difficulty = static_cast<std::uint8_t>(trial == 4 ? 2 : trial);
            const bool shield = trial == 4, lethal = difficulty && !shield;
            Frames w(id, surface, portal_rules);
            Input setup{SetDifficulty{difficulty}, SetGameRule{"fireDamage", 0}, SetGameRule{"doFireTick", 0},
                        SetGameRule{"naturalRegeneration", 0}, SetGameRule{"keepInventory", 1},
                        PlayerPresence{traveler, feet}, PlayerMode{traveler, 0},
                        PlayerPresence{observer, {8.5, -60, 5.5}}, PlayerPresence{ghost, {10.5, -60, 9.5}, true},
                        PlayerPresence{remote, {19.5, -60, 8.5}}, PlayerMode{remote, 0}};
            for (int x = 1; x <= 15; ++x)
                for (int z = 1; z <= 15; ++z) setup.push_back(place({x, -61, z}, blocks::obsidian()));
            if (shield)
                for (int y = -60; y <= -58; ++y)
                    for (int z = 7; z <= 9; ++z) setup.push_back(place({10, y, z}, blocks::obsidian()));
            setup.push_back(place(point, registry_block("respawn_anchor", {{"charges", "1"}})));
            w.step(std::move(setup));
            w.step({PlayerUse{observer, 36, point, Direction::up, south, south, false, false, 3, 3}});
            const auto victim = traveler_at(w, surface, !lethal);
            const float amount[] = {0, 22.151498794555664f, 42.30299758911133f, 63.454498291015625f, 1};
            require(victim.living.dead == lethal && victim.living.last_hurt == amount[trial] &&
                    victim.living.health == (lethal ? 0 : shield ? 19 : 20), "observed amount and shielding");
            require(!victim.respawn && victim.last_death.has_value() == lethal, "no new spawn or phantom death");
            for (const auto who : {observer, ghost, remote})
                require(w.strict->player(who)->avatar->living.health == 20, "creative, spectator and distant players survive");
            auto events = w.strict->trace();
            auto count = 0, hurt = 0;
            for (auto i = events.begin(); i != events.end(); ++i) {
                if (i->kind == TraceKind::player_hurt) {
                    require(i->pos == point && i->a == traveler.hi && i->b == traveler.lo &&
                            (i->c & 255) == static_cast<unsigned>(Harm::bad_respawn_point), "source and victim");
                    ++hurt;
                }
                if (i->kind != TraceKind::player_blast) continue;
                const auto v = std::next(i);
                require(v != events.end() && v->kind == TraceKind::player_impulse, "contiguous per-player impulse");
                const PlayerKey key{i->a, i->b};
                const auto vec = Vec3{bits_double(v->a), bits_double(v->b), bits_double(v->c)};
                const auto x = 0.6519122912572658, y = 0.24338058977223262;
                if (key == traveler) require(vec == (shield ? Vec3{} : Vec3{x, y, 0}), "normal or shielded push");
                else require(key == observer && vec == Vec3{0, y, -x}, "creative player receives own push");
                ++count;
            }
            require(count == 2 && hurt == (difficulty ? 1 : 0), "spectators and distant players excluded");
            int fires = 0;
            for (int x = 1; x <= 15; ++x)
                for (int z = 1; z <= 15; ++z)
                    if (w.read({x, -60, z}) == registry_block("fire")) ++fires;
            require(fires > 0 && fires < 225, "some supported empty cells ignite on the fixed seed");
            w.restore(w.strict->dump());
            if (lethal) {
                w.step({PlayerRespawn{traveler, {14.5, -60, 8.5}}});
                require(!traveler_at(w, surface).living.dead, "restored lethal blast allows respawn");
            }
        }
    }
}

CIRCUIT_TEST("a bed explodes at the head in the Nether and releases the victim before the next command") {
    constexpr BlockPos foot{8, 81, 8}, head{8, 81, 9};
    for (auto id : releases) {
        Frames w(id, nether, portal_rules);
        w.step({SetDifficulty{2}, SetGameRule{"keepInventory", 1},
                place({8, 80, 8}, blocks::obsidian()), place({8, 80, 9}, blocks::obsidian()),
                place(foot, bed_part(false, false)), place(head, bed_part(true, false)),
                PlayerPresence{traveler, {6.5, 81, 8.5}}, PlayerMode{traveler, 0},
                PlayerPresence{observer, {5.5, 81, 9.5}}, PlayerMode{observer, 0}});
        w.step({PlayerUse{traveler, 36, foot, Direction::up, south, south, false, true, 3, 3}});
        const auto a = traveler_at(w, nether, false);
        require(a.living.dead && !a.respawn && w.strict->player(observer)->avatar->living.dead &&
                w.strict->dump().level(nether).presences.empty(), "all nearby victims gone, no invalid bed binding");
        const auto trace = w.strict->trace();
        const auto blast = std::ranges::find(trace, TraceKind::explosion, &TraceRecord::kind);
        require(blast != trace.end() && blast->pos == head && std::ranges::count(trace, TraceKind::player_hurt,
                &TraceRecord::kind) == 2, "one hit per player at the pillow");
        w.restore(w.strict->dump());
    }
}

CIRCUIT_TEST("water entering a detonated anchor protects the surrounding blocks without canceling player hurt") {
    constexpr BlockPos source{8, -60, 8}, glass{7, -60, 8}, side{9, -60, 8};
    const PlayerUse use{observer, 36, source, Direction::up, south, south, false, false, 3, 3};
    for (auto id : releases) {
        Frames w(id, surface, portal_rules);
        const auto window = blocks::glass();
        w.step({SetDifficulty{2}, SetGameRule{"keepInventory", 1}, SetGameRule{"fireDamage", 0},
                PlayerPresence{observer, {8.5, -60, 5.5}}, PlayerPresence{traveler, {8.5, -60, 11.5}},
                PlayerMode{traveler, 0}, place(glass, window), place(source, registry_block("respawn_anchor", {{"charges", "1"}}))});
        const auto common = w.strict->dump();
        const auto check = [&](BlockPos at, BlockState water, bool flowing_below, bool glass_survives) {
            w.restore(common);
            w.step({place(side.relative(Direction::down), flowing_below ? blocks::water_flowing(7) : blocks::obsidian()),
                    place(at, water), use});
            require((w.read(glass) == window) == glass_survives, "flow direction decides whether the glass survives");
            require(traveler_at(w, surface, false).living.dead, "flooding does not cancel damage to players");
            require(w.read(source) != registry_block("respawn_anchor", {{"charges", "1"}}), "charged block always consumed");
        };
        for (bool below : {false, true}) {
            check(side, blocks::water_source(), below, true);
            for (std::uint8_t level = 1; level < 8; ++level)
                check(side, blocks::water_flowing(level), below, !below && level < 7);
            check(side, blocks::water_falling(), below, !below);
        }
        check(source.relative(Direction::up), blocks::water_flowing(7), false, true);
        check(source.relative(Direction::down), blocks::water_source(), false, false);
        check({9, -60, 9}, blocks::water_source(), false, false);
        check(side, registry_block("oak_slab", {{"waterlogged", "true"}}), false, true);
    }
}
} // namespace
