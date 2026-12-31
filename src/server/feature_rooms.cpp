// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_faces.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <bit>
#include <numeric>

namespace circuit::server::features {
namespace {
using namespace caves;
using gameplay::BlockEntity;
using gameplay::BlockType;
using gameplay::DeferredLoot;

constexpr auto dungeon = "minecraft:chests/simple_dungeon";

struct Chests {
    std::array<Slot, 6> slots{};
    explicit Chests(const Compiler& c) {
        for (const auto d : contracts::horizontal_directions)
            slots[std::to_underlying(d)] = c.plan.materials.add(gameplay::blocks::chest(d), true);
    }

    bool place(Window& view, Site pos, Direction facing, Stream& rng, bool bonus) const {
        BlockEntity box{};
        box.kind = BlockType::chest;
        box.slots.resize(27);
        // Keep the signed low half of the decoration long. The chest's
        // private loot draw is deferred until its first inventory access.
        auto seed = std::bit_cast<std::int64_t>(gameplay::decoration::long_word(rng.source));
        if (!seed) seed = 1;
        if (bonus) box.loot = {DeferredLoot::Table::spawn_bonus_chest, seed};
        else box.loot = {DeferredLoot::Table::named, seed, dungeon};
        return view.install(pos, slots[std::to_underlying(facing)], std::move(box));
    }
};

Action bonus(const Compiler& c) {
    Chests chests(c);
    const auto torch = c.block("minecraft:torch");
    return [chests, torch](Window& view, Site p, Stream& rng) {
        std::array<int, 16> xs, zs;
        std::iota(xs.begin(), xs.end(), 0);
        std::iota(zs.begin(), zs.end(), 0);
        mix(xs, rng);
        mix(zs, rng);
        const auto base = contracts::chunk_origin(contracts::chunk_of(p));
        for (int x : xs) for (int z : zs) {
            auto q = shift(base, x, 0, z);
            q.y = view.top(q, Surface::no_leaves);
            if (!view.inside(q) || (!view.at(q).air && view.at(q).solid)) continue;
            if (!chests.place(view, q, Direction::north, rng, true)) continue;
            for (auto dir : contracts::horizontal_directions) {
                const auto lamp = q.relative(dir);
                const auto& floor = view.at(up(lamp, -1));
                if (view.at(lamp).air && gameplay::registry::supports_middle(floor.raw, Direction::up, view.plan.release))
                    view.put(lamp, torch);
            }
            return true;
        }
        return false;
    };
}

struct Room {
    Chests chests;
    Names protect;
    Slot spawner, cobble, mossy, air;
    explicit Room(const Compiler& c)
        : chests(c), protect(protected_cells(c)), spawner(c.plan.materials.special(c.plan.release, "minecraft:spawner")),
          cobble(c.block("minecraft:cobblestone")), mossy(c.block("minecraft:mossy_cobblestone")),
          air(c.block("minecraft:cave_air")) {}

    bool operator()(Window& view, Site p, Stream& rng) const {
        const int xwall = 3 + rng.below(2);
        const int zwall = 3 + rng.below(2);
        const auto edge = [&](int x, int z) { return std::abs(x) == xwall || std::abs(z) == zwall; };
        int openings{};
        for (int x = -xwall; x <= xwall; ++x) for (int z = -zwall; z <= zwall; ++z) {
            const auto base = shift(p, x, 0, z);
            if (!view.at(up(base, -1)).solid || !view.at(up(base, 4)).solid) return false;
            if (edge(x, z) && view.at(base).air && view.at(up(base)).air && ++openings > 5) return false;
        }
        if (!openings) return false;
        for (int x = -xwall; x <= xwall; ++x) for (int y = 3; y >= -1; --y)
            for (int z = -zwall; z <= zwall; ++z) {
                const auto q = shift(p, x, y, z);
                const auto& before = view.at(q);
                const bool preserve = protect.contains(before.name);
                if (y >= 0 && !edge(x, z)) {
                    if (!preserve) view.put(q, air);
                } else if (q.y > view.plan.shape.min_y && !view.at(up(q, -1)).solid) {
                    if (!preserve) view.put(q, air);
                } else if (before.solid && before.name != "chest") {
                    const auto brick = y == -1 && rng.below(4) != 0 ? mossy : cobble;
                    if (!preserve) view.put(q, brick);
                }
            }

        for (int box = 0; box < 2; ++box) for (int attempt = 0; attempt < 3; ++attempt) {
            const int x = 1 - xwall + rng.below(2 * xwall - 1);
            const int z = 1 - zwall + rng.below(2 * zwall - 1);
            const auto q = shift(p, x, 0, z);
            if (!view.at(q).air) continue;
            unsigned neighbours{};
            auto front = Direction::north;
            for (const auto dir : contracts::horizontal_directions) {
                const auto& near = view.at(q.relative(dir));
                if (!near.solid) continue;
                ++neighbours;
                if (near.name != "chest") front = contracts::opposite(dir);
            }
            if (neighbours == 1 && chests.place(view, q, front, rng, false)) break;
        }
        using Mob = contracts::SpawnerMob;
        constexpr std::array mobs{Mob::skeleton, Mob::zombie, Mob::zombie, Mob::spider};
        if (protect.contains(view.at(p).name)) return true;
        BlockEntity cage{};
        cage.kind = BlockType::other;
        cage.spawner.emplace(mobs[rng.below(4)]);
        return view.install(p, spawner, std::move(cage));
    }
};
} // namespace

Action Compiler::rooms(std::string_view id, const Json& config) const {
    if (config.kind() != Kind::object || !config.members().empty()) return {};
    const bool start = id == "minecraft:bonus_chest";
    if (!start && id != "minecraft:monster_room") return {};
    const auto table = start ? DeferredLoot::bonus_name : std::string_view{dungeon};
    if (!std::ranges::contains(plan.loot_tables, table)) plan.loot_tables.emplace_back(table);
    if (start) return bonus(*this);
    return Room(*this);
}
} // namespace circuit::server::features
