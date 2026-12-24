// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include "excavation_data.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/end_spike.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::features {
namespace {
using namespace trees;
using protocol::nbt::Tag;

struct Chorus {
    Slot flower;
    std::array<Slot, 64> stem{};
    explicit Chorus(const Compiler& c) {
        auto& table = c.plan.materials;
        flower = table.alter(c.block("minecraft:chorus_flower"), "age", "5");
        const auto plant = c.block("minecraft:chorus_plant");
        constexpr std::array<std::string_view, 6> keys{"down", "up", "north", "south", "west", "east"};
        for (int mask = 0; mask < 64; ++mask) {
            auto v = plant;
            for (int i = 0; i < 6; ++i) v = table.alter(v, keys[i], (mask >> i) & 1 ? "true" : "false");
            stem[mask] = v;
        }
    }

    bool grow(Window& view, Site root, Stream& rng) const {
        if (!view.at(root).air || view.at(up(root, -1)).name != "end_stone") return false;
        std::set<Site> plants, tips;
        const auto free = [&](Site p) {
            return view.inside(p) && view.at(p).air && !plants.contains(p);
        };
        const auto open = [&](Site p, std::optional<Site> prior = {}) {
            return std::ranges::all_of(sides, [&](Direction dir) {
                const auto beside = p.relative(dir);
                return prior == beside || free(beside);
            });
        };
        const auto sprout = [&](auto&& self, Site p, int depth) -> void {
            plants.insert(p);
            const int h = 1 + rng.below(4) + int(!depth);
            for (int i = 0; i < h; ++i) {
                view.consume();
                p = up(p);
                if (!free(p) || !open(p)) return;
                plants.insert(p);
            }
            const int n = depth == 4 ? 0 : rng.below(4) + int(!depth);
            bool forks{};
            for (int i = 0; i < n; ++i) {
                const auto q = p.relative(sides[rng.below(4)]);
                if (std::abs(q.x - root.x) >= 8 || std::abs(q.z - root.z) >= 8 || !free(q) ||
                    !free(up(q, -1)) || !open(q, p)) continue;
                forks = true;
                self(self, q, depth + 1);
            }
            if (!forks) tips.insert(p);
        };
        sprout(sprout, root, 0);
        for (auto p : plants) {
            unsigned mask{};
            for (auto dir : contracts::all_directions) {
                const Site adj = p.relative(dir);
                const auto name = view.at(adj).name;
                if (plants.contains(adj) || name == "chorus_plant" || name == "chorus_flower" ||
                    (dir == Direction::down && name == "end_stone"))
                    mask |= 1u << static_cast<unsigned>(dir);
            }
            view.put(p, tips.contains(p) ? flower : stem[mask]);
        }
        return !plants.empty();
    }
};

Action spikes(const Compiler& compiler, const Json& config) {
    using namespace gameplay::end_spike;
    const auto* beam = config.find("crystal_beam_target");
    const auto* immune = config.find("crystal_invulnerable");
    const auto* list = config.find("spikes");
    fields(config, int(beam != nullptr) + int(immune != nullptr) + int(list != nullptr));
    if (immune && immune->kind() != Kind::boolean) unsupported("crystal immunity");
    gameplay::CrystalPayload gem{};
    gem.invulnerable = immune && immune->as_bool();
    if (beam) gem.beam = position(*beam, contracts::world_border);
    if (!gem.valid() || (list && (list->kind() != Kind::array || list->items().size() > 1024)))
        unsupported("End spike parameters");
    std::vector<Pillar> pillars;
    if (!list || list->items().empty()) {
        const auto all = ring(compiler.plan.seed);
        pillars.assign(all.begin(), all.end());
    } else {
        constexpr int edge = contracts::world_border;
        for (const auto& value : list->items()) {
            const auto* cage_flag = value.find("guarded");
            fields(value, 4 + int(cage_flag != nullptr));
            if (cage_flag && cage_flag->kind() != Kind::boolean) unsupported("End spike cage");
            Site at{integer(value, "centerX", -edge, edge - 1), integer(value, "height", -2048, 2047),
                    integer(value, "centerZ", -edge, edge - 1)};
            pillars.push_back({at, integer(value, "radius", 1, 16), cage_flag && cage_flag->as_bool()});
        }
    }
    for (const auto& pillar : pillars)
        if (!compiler.plan.shape.contains_y(pillar.pedestal.y) ||
            !compiler.plan.shape.contains_y(pillar.pedestal.y + 1))
            unsupported("End spike height outside world");
    const auto obsidian = compiler.block("minecraft:obsidian");
    const auto bedrock = compiler.block("minecraft:bedrock");
    const auto fire = compiler.block("minecraft:fire");
    const auto iron = compiler.block("minecraft:iron_bars");
    std::array<Slot, 16> bars{};
    for (int bits = 0; bits < 16; ++bits) {
        auto slot = iron;
        for (int i = 0; i < 4; ++i)
            slot = compiler.plan.materials.alter(slot, faces[i], (bits >> i) & 1 ? "true" : "false");
        bars[bits] = slot;
    }
    compiler.plan.residents = true;
    return [pillars = std::move(pillars), obsidian, bedrock, fire, bars, gem](Window& view, Site start, Stream& rng) {
        for (const auto& [center, radius, guarded] : pillars) {
            if (contracts::chunk_of(center) != contracts::chunk_of(start)) continue;
            for (int z = -radius; z <= radius; ++z)
                for (int x = -radius; x <= radius; ++x) {
                    const bool solid = x * x + z * z <= radius * radius + 1;
                    for (int y = solid ? view.plan.shape.min_y : 66; y <= center.y + 10; ++y) {
                        const Site p{center.x + x, y, center.z + z};
                        if (solid && y < center.y) view.put(p, obsidian);
                        else if (y >= 66) view.put(p, 0);
                    }
                }
            if (guarded) {
                for (int y = 0; y <= 3; ++y)
                    for (int z = -2; z <= 2; ++z)
                        for (int x = -2; x <= 2; ++x) {
                            if (!cage(x, y, z)) continue;
                            const int links = cage(x, y, z - 1) | (cage(x + 1, y, z) << 1) |
                                              (cage(x, y, z + 1) << 2) | (cage(x - 1, y, z) << 3);
                            view.put(shift(center, x, y, z), bars[links]);
                        }
            }
            view.put(center, bedrock);
            view.put(up(center), fire);
            gameplay::Entity actor(gameplay::EntityKind::end_crystal);
            actor.position = {center.x + .5, center.y + 1., center.z + .5};
            actor.crystal() = gem;
            actor.crystal().yaw = rng.unit() * 360.f;
            view.resident(std::move(actor));
        }
        return true;
    };
}
Action gateway(const Compiler& c, const Json& config) {
    const bool exit = config.find("exit");
    fields(config, 1 + exit);
    const auto& exact = field(config, "exact");
    if (exact.kind() != Kind::boolean) unsupported("gateway precision");
    const auto frame = c.block("minecraft:bedrock");
    const auto portal = c.plan.materials.special(c.plan.release, "minecraft:end_gateway");
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    auto& g = box.gateway.emplace();
    if (exit) {
        const auto p = position(field(config, "exit"), contracts::world_border);
        if (!contracts::within_border(p) || p.y < -4064 || p.y > 4062) unsupported("gateway exit");
        g.exit = p;
        g.exact = exact.as_bool();
    }
    return [frame, portal, box = std::move(box)]
           (Window& view, Site p, Stream&) {
        if (!view.inside(p)) return false;
        for (int z = -1; z <= 1; ++z)
            for (int y = -2; y <= 2; ++y)
                for (int x = -1; x <= 1; ++x) {
                    const auto at = shift(p, x, y, z);
                    const int span = std::abs(x) + std::abs(z);
                    if (!y && !span) view.install(at, portal, box);
                    else view.put(at, y != 0 && std::abs(y) + span <= 2 ? frame : 0);
                }
        return true;
    };
}

Action well(const Compiler& c) {
    const auto wall = c.block("minecraft:sandstone");
    const auto slab = c.block("minecraft:sandstone_slab");
    const auto water = c.block("minecraft:water");
    const auto sand = c.block("minecraft:sand");
    const auto find = c.plan.materials.special(c.plan.release, "minecraft:suspicious_sand");
    return [wall, slab, water, sand, find](Window& view, Site p, Stream& rng) {
        p = up(p);
        while (p.y > view.plan.shape.min_y + 2 && view.at(p).air) p = up(p, -1);
        if (view.get(p) != sand || !view.inside(up(p, -2))) return false;
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z)
                if (view.at(shift(p, x, -1, z)).air && view.at(shift(p, x, -2, z)).air) return false;
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z) {
                auto q = shift(p, x, 0, z);
                for (int y = -2; y <= 0; ++y) view.put(up(q, y), wall);
                if (std::abs(x) == 2 || std::abs(z) == 2) {
                    view.put(up(q), !x || !z ? slab : wall);
                    continue;
                }
                if (x && z)
                    for (int y = 1; y <= 3; ++y) view.put(up(q, y), wall);
                view.put(up(q, 4), !x && !z ? wall : slab);
            }
        const std::array pool{p, p.relative(Direction::east), p.relative(Direction::south),
                             p.relative(Direction::west), p.relative(Direction::north)};
        for (auto spot : pool) {
            view.put(spot, water);
            view.put(up(spot, -1), sand);
        }
        // The two depths draw independently. Both can refer to the
        // same horizontal position and have distinct packed seeds.
        for (int depth = 1; depth <= 2; ++depth) {
            const auto q = up(pool[rng.below(5)], -depth);
            const auto seed = protocol::pack_position({q.x, q.y, q.z});
            view.install(q, find, buried("minecraft:archaeology/desert_well", seed));
        }
        return true;
    };
}
} // namespace

Action Compiler::sites(std::string_view id, const Json& data) const {
    if (id == "minecraft:end_spike") return spikes(*this, data);
    if (id == "minecraft:end_gateway") return gateway(*this, data);
    if (id == "minecraft:chorus_plant" && data.members().empty()) {
        return [plant = Chorus(*this)](Window& v, Site p, Stream& random) { return plant.grow(v, p, random); };
    }
    if (id == "minecraft:desert_well" && data.members().empty()) return well(*this);
    return {};
}
} // namespace circuit::server::features
