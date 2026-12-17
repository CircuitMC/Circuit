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
} // namespace
