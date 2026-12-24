// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Things that can happen to any world: its players leave, its columns are
// unloaded, its creatures are hit. tests/support/saved_ticks.cpp lets each
// of them happen to the worlds of the existing cases, which know them only
// one at a time.
#include "scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::test {

struct Disturbance {
    std::string_view name;
    // The commands of the first tick, then those of a tick n (from 1).
    std::function<void(const WorldDump&, std::vector<Command>&)> start;
    std::function<void(const WorldDump&, unsigned, std::vector<Command>&)> later{};
    unsigned ticks{8};
    // Changes the world the copies start from.
    std::function<void(WorldDump&)> prepare{};
};

namespace disturb {
using Out = std::vector<Command>;
inline void add(Out& out, CommandBody body, DimensionId level) {
    // Admissions only have to ascend.
    out.push_back({(std::uint64_t{1} << 40) + out.size(), std::move(body), level});
}
// Each creature and object of the world, without flooding it.
template <class F>
void bodies(const WorldDump& w, F&& f) {
    for (const auto& level : w.levels) {
        std::size_t n = 0;
        for (const auto& e : level.entities)
            if (e.kind != EntityKind::item && e.kind != EntityKind::experience_orb && n++ < 24) f(level.dimension, e);
    }
}
template <class F>
void players(const WorldDump& w, F&& f) {
    for (const auto& p : w.players)
        if (p.avatar) f(p.player, *p.avatar);
}
inline BlockState block(std::string_view name) {
    return BlockState::registered(registry::block(registry::find_block("1.21.4", name).value()).default_state);
}
inline SummonEntity thrown(std::string_view type, Vec3 from, Vec3 speed) {
    SummonEntity out{std::string(type), from, speed};
    const auto name = type.substr(type.find(':') + 1);
    const auto item = [](std::string_view id) { return ItemStack{items::by_name(id).value(), 1}; };
    if (name == "egg") out.projectile.emplace().item = item(type);
    else if (name == "trident") {
        out.projectile.emplace().item = item(type);
        out.projectile->flight.emplace();
    } else if (name.ends_with("fireball") || name == "wither_skull" || name == "wind_charge") {
        if (name.ends_with("fireball")) out.projectile.emplace().item = item("minecraft:fire_charge");
        else out.projectile.emplace();
        auto& launch = out.projectile->directional.emplace();
        launch.acceleration = name == "wind_charge" ? 0. : .1;
        launch.power = name == "fireball" ? 1 : 0;
    } else if (name == "end_crystal") out.crystal.emplace();
    return out;
}

// A block in or beside every body.
inline Disturbance around(std::string_view name, std::string_view what, BlockPos offset, unsigned ticks = 12) {
    return {name, [what = std::string(what), offset](const WorldDump& w, Out& out) {
        bodies(w, [&](DimensionId level, const Entity& e) {
            const auto at = block_of(e.position);
            add(out, place({at.x + offset.x, at.y + offset.y, at.z + offset.z}, block(what)), level);
        });
        players(w, [&](PlayerKey, const PlayerAvatar& a) {
            const auto at = block_of(a.position);
            add(out, place({at.x + offset.x, at.y + offset.y, at.z + offset.z}, block(what)), a.dimension);
        });
    }, {}, ticks};
}
inline Disturbance shot(std::string_view name, std::string_view what, Vec3 offset, Vec3 speed, unsigned volleys = 1, int fuse = 80) {
    const auto fire = [what = std::string(what), offset, speed, fuse](const WorldDump& w, Out& out) {
        bodies(w, [&](DimensionId level, const Entity& e) {
            auto body = thrown(what, {e.position.x + offset.x, e.position.y + offset.y, e.position.z + offset.z}, speed);
            body.fuse = fuse;
            add(out, std::move(body), level);
        });
    };
    return {name, fire, [fire, volleys](const WorldDump& w, unsigned n, Out& out) { if (n % 3 == 0 && n / 3 < volleys) fire(w, out); },
            volleys * 3 + 9};
}
inline Disturbance trip(std::string_view name, Vec3 delta, std::optional<DimensionId> to = {}, bool arrives = false) {
    return {name, [=](const WorldDump& w, Out& out) {
        players(w, [&](PlayerKey key, const PlayerAvatar& a) {
            const Vec3 goal{a.position.x + delta.x, a.position.y + delta.y, a.position.z + delta.z};
            if (arrives) add(out, AddTicket{900000, chunk_of(block_of(goal)), 1}, to.value_or(a.dimension));
            add(out, PlayerTransport{key, PlayerTransport::Mode::teleport, goal}, to.value_or(a.dimension));
        });
    }};
}
// Leaves every creature one point of health, so that the next wound kills it.
inline void weaken(WorldDump& w) {
    for (auto& level : w.levels)
        for (auto& e : level.entities) {
            auto weak = e;
            bool changed = true;
            if (animal_species(e.kind)) changed = e.animal_health() > 1 && weak.set_animal_health(1, e.animal_last_hit());
            else if (e.has_ground_body() && e.hostile_mob().health > 1) weak.hostile_mob().health = 1;
            else if (e.undead_family() && e.undead().health > 1) weak.undead().health = 1;
            else if (e.fish_family() && e.fish().health > 1) weak.fish().health = 1;
            else changed = false;
            if (changed && !entity_payload_fault(weak)) e = std::move(weak);
        }
}
inline Disturbance mortal(std::string_view name, Disturbance how) {
    how.name = name;
    how.prepare = weaken;
    return how;
}
// The move command, with every body as a target of its own.
inline Disturbance moved(std::string_view name, Vec3 delta, std::optional<double> height = {}, unsigned ticks = 40) {
    return {name, [=](const WorldDump& w, Out& out) {
        bodies(w, [&](DimensionId level, const Entity& e) {
            const auto at = block_of(e.position);
            StoredPlacement body{at, at, 0, false, {}, {}};
            body.return_only = true;
            body.operation = MoveActors{Vec3{e.position.x + delta.x, height.value_or(e.position.y + delta.y), e.position.z + delta.z},
                                        {BoundActor{e.id, e.uuid.high, e.uuid.low, level}}, {{-30.f, 20.f}}};
            add(out, std::move(body), level);
        });
    }, {}, ticks};
}
} // namespace disturb

inline const std::vector<Disturbance>& disturbances() {
    using namespace disturb;
    static const std::vector<Disturbance> all = [] {
        std::vector<Disturbance> out{
            {"nothing", [](const WorldDump&, Out&) {}, {}, 40},
            moved("bodies moved a few blocks", {2, 1, -1}),
            moved("bodies moved above the ceiling", {}, 400.),
            moved("bodies moved far above the ceiling", {}, 4095.),
            moved("bodies moved below the floor", {}, -70.),
            moved("bodies moved into the void", {}, -200.),
            trip("players teleported out of the loaded columns", {4000, 0, 0}),
            trip("players teleported far away", {1000, 0, 1000}, {}, true),
            trip("players teleported a few blocks", {3, 1, 2}),
            trip("players teleported above the world", {0, 400, 0}),
            trip("players teleported below the world", {0, -300, 0}),
            trip("players teleported to the Nether", {}, DimensionId::the_nether, true),
            trip("players teleported to the End", {}, DimensionId::the_end, true),
            {"players leave", [](const WorldDump& w, Out& out) {
                for (const auto& level : w.levels)
                    for (const auto& p : level.presences)
                        add(out, PlayerPresence{p.player, p.position, false, false}, level.dimension);
            }},
            {"players die", [](const WorldDump& w, Out& out) {
                players(w, [&](PlayerKey key, const PlayerAvatar& a) { add(out, PlayerHurt{key, 1000.f, 0}, a.dimension); });
            }, {}, 30},
            {"players become spectators", [](const WorldDump& w, Out& out) {
                players(w, [&](PlayerKey key, const PlayerAvatar& a) { add(out, PlayerMode{key, 3}, a.dimension); });
            }},
            {"players drop their hands", [](const WorldDump& w, Out& out) {
                players(w, [&](PlayerKey key, const PlayerAvatar& a) {
                    for (std::uint8_t slot = hotbar_first; slot <= offhand_slot; ++slot) add(out, SetPlayerSlot{key, slot, {}}, a.dimension);
                });
            }},
            {"columns are unloaded for a while", [](const WorldDump& w, Out& out) {
                // A connected player always keeps a ticket, so nobody sits in
                // a vehicle of an unloaded column.
                for (const auto& p : w.players) if (p.avatar && p.avatar->vehicle.value) return;
                for (const auto& t : w.tickets) add(out, RemoveTicket{t.id}, t.dimension);
            }, [](const WorldDump& w, unsigned n, Out& out) {
                if (n != 6) return;
                std::uint32_t id = 900000;
                for (const auto& level : w.levels)
                    for (const auto& c : level.chunks)
                        if (id < 900020) add(out, AddTicket{id++, c.pos, 0}, level.dimension);
            }, 16},
            {"the difficulty becomes peaceful", [](const WorldDump&, Out& out) {
                add(out, SetDifficulty{0}, DimensionId::overworld);
            }},
            {"the difficulty becomes hard at midnight", [](const WorldDump&, Out& out) {
                add(out, SetDifficulty{3}, DimensionId::overworld);
                add(out, SetDayTime{18000}, DimensionId::overworld);
            }, {}, 30},
            {"noon", [](const WorldDump&, Out& out) { add(out, SetDayTime{6000}, DimensionId::overworld); }, {}, 30},
            {"every other body is removed", [](const WorldDump& w, Out& out) {
                bool odd = false;
                for (const auto& level : w.levels)
                    for (const auto& e : level.entities)
                        if ((odd = !odd)) add(out, RemoveEntity{e.id}, level.dimension);
            }},
            {"every second body is removed", [](const WorldDump& w, Out& out) {
                bool odd = true;
                for (const auto& level : w.levels)
                    for (const auto& e : level.entities)
                        if ((odd = !odd)) add(out, RemoveEntity{e.id}, level.dimension);
            }},
            around("lava", "lava", {}, 60),
            around("water", "water", {}, 20),
            around("fire", "fire", {}, 40),
            around("cactus", "cactus", {1, 0, 0}, 20),
            around("a wall around the head", "stone", {0, 1, 0}, 40),
            around("no floor", "air", {0, -1, 0}, 40),
            around("powder snow", "powder_snow", {}, 40),
            around("a magma block", "magma_block", {0, -1, 0}, 30),
            around("a nether portal", "nether_portal", {}, 20),
            around("a slime block and a piston", "slime_block", {0, -1, 0}, 20),
            shot("arrows", "minecraft:arrow", {-1.5, .5, 0}, {1.6, 0, 0}, 12),
            shot("snowballs", "minecraft:snowball", {-1.5, .5, 0}, {1.2, 0, 0}, 3),
            shot("eggs", "minecraft:egg", {-1.5, .5, 0}, {1.2, 0, 0}, 3),
            shot("primed TNT", "minecraft:tnt", {.5, 0, .5}, {}, 1, 2),
            shot("much primed TNT", "minecraft:tnt", {0, 0, 0}, {}, 4, 1),
            shot("lightning", "minecraft:lightning_bolt", {}, {}, 2),
            shot("fireballs", "minecraft:fireball", {-1.5, .5, 0}, {.8, 0, 0}, 2),
            shot("small fireballs", "minecraft:small_fireball", {-1.5, .5, 0}, {.8, 0, 0}, 4),
            shot("wither skulls", "minecraft:wither_skull", {-1.5, .5, 0}, {.8, 0, 0}, 3),
            shot("tridents", "minecraft:trident", {-1.5, .5, 0}, {1.6, 0, 0}, 4),
            shot("wind charges", "minecraft:wind_charge", {-1.5, .2, 0}, {.8, 0, 0}, 3),
            shot("end crystals", "minecraft:end_crystal", {0, 0, 1}, {}),
            mortal("mortally wounded bodies in the void", moved("", {}, -200., 25)),
            mortal("mortally wounded bodies in lava", around("", "lava", {}, 25)),
            mortal("mortally wounded bodies in cactus", around("", "cactus", {1, 0, 0}, 25)),
            mortal("mortally wounded bodies under arrows", shot("", "minecraft:arrow", {-1.5, .5, 0}, {1.6, 0, 0})),
            mortal("mortally wounded bodies under small fireballs", shot("", "minecraft:small_fireball", {-1.5, .5, 0}, {.8, 0, 0})),
            mortal("mortally wounded bodies by primed TNT", shot("", "minecraft:tnt", {.5, 0, .5}, {}, 1, 2)),
        };
        return out;
    }();
    return all;
}

} // namespace circuit::test
