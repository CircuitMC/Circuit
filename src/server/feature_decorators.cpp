// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::features::trees {
namespace {
using gameplay::registry::Property;

template<class T>
void permute(Stream& rng, std::vector<T>& list) {
    for (auto count = static_cast<int>(list.size()); count > 1; --count)
        std::swap(list[count - 1], list[rng.below(count)]);
}

Decorator nest(const Compiler& c, float frequency) {
    const std::array props{Property{"facing", "south"}, Property{"honey_level", "0"}};
    auto nest = c.plan.materials.special(c.plan.release, "minecraft:bee_nest", props);
    return [nest, frequency](Growth& g) {
        if (g.rng.unit() >= frequency || g.logs.empty()) return;
        const auto y = g.leaves.empty() ? std::min(g.logs.back().y, g.logs.front().y + 1 + g.rng.below(3))
                                       : std::max(g.logs.front().y + 1, g.leaves.front().y - 1);
        std::vector<Site> sites;
        for (auto log : g.logs) {
            if (log.y != y) continue;
            for (auto dir : sides)
                if (dir != Direction::north) sites.push_back(log.relative(dir));
        }
        permute(g.rng, sites);
        for (auto p : sites) {
            if (!g.view.inside(p) || !g.view.at(p).air || !g.view.at(p.relative(Direction::south)).air) continue;
            gameplay::BlockEntity box;
            box.kind = gameplay::BlockType::other;
            auto& occupants = box.hive.edit().bees;
            const int count = 2 + g.rng.below(2);
            for (int i = 0; i < count; ++i) occupants.emplace_back().ticks = g.rng.below(599);
            g.view.install(p, nest, std::move(box));
            return;
        }
    };
}

Decorator heart(const Compiler& c, float frequency) {
    const bool modern = c.plan.release != "1.21.4";
    const std::array props{Property{"axis", "y"}, Property{"natural", "true"},
                           modern ? Property{"creaking_heart_state", "dormant"} : Property{"active", "true"}};
    auto slot = c.plan.materials.special(c.plan.release, "minecraft:creaking_heart", props);
    gameplay::BlockEntity box;
    box.kind = gameplay::BlockType::other;
    box.heart.edit();
    return [frequency, slot, box](Growth& g) {
        if (g.rng.unit() >= frequency) return;
        auto candidates = g.logs;
        permute(g.rng, candidates);
        for (auto p : candidates) {
            if (!std::ranges::all_of(contracts::all_directions, [&](Direction d) {
                auto name = g.view.at(p.relative(d)).name;
                return name.ends_with("_log") || name.ends_with("_wood");
            })) continue;
            g.view.install(p, slot, box);
            break;
        }
    };
}

Decorator vine(const Compiler& c, bool leaves, float probability) {
    const auto base = c.block("minecraft:vine");
    std::array<Slot, 4> states{};
    for (int i = 0; i < 4; ++i) states[i] = c.plan.materials.alter(base, faces[(i + 2) % 4], "true");
    return [leaves, probability, states](Growth& g) {
        for (auto p : leaves ? g.leaves : g.logs) {
            for (int i : {3, 1, 0, 2}) {
                if (leaves ? g.rng.unit() >= probability : !g.rng.below(3)) continue;
                auto at = p.relative(sides[i]);
                for (int j = 0; j <= (leaves ? 4 : 0) && g.view.at(at).air; ++j) {
                    g.view.put(at, states[i]);
                    at = up(at, -1);
                }
            }
        }
    };
}

Decorator cocoa(const Compiler& c, float frequency) {
    const auto base = c.block("minecraft:cocoa");
    std::array<std::array<Slot, 3>, 4> ages{};
    for (int i = 0; i < 4; ++i) {
        Slot facing = c.plan.materials.alter(base, "facing", faces[i]);
        for (int j = 0; j < 3; ++j)
            ages[i][j] = c.plan.materials.alter(facing, "age", std::to_string(j));
    }
    return [frequency, ages](Growth& g) {
        if (g.rng.unit() >= frequency || g.logs.empty()) return;
        for (auto p : g.logs) {
            if (p.y >= g.logs.front().y + 3) break;
            for (int i = 0; i < 4; ++i) {
                if (g.rng.unit() > .25f) continue;
                auto q = p.relative(contracts::opposite(sides[i]));
                if (g.view.at(q).air) g.view.put(q, ages[i][g.rng.below(3)]);
            }
        }
    };
}

Decorator attachments(const Compiler& c, const Json& data) {
    fields(data, 7);
    auto material = c.palette(field(data, "block_provider"));
    const auto& directions = field(data, "directions");
    if (directions.kind() != Kind::array || directions.items().empty() || directions.items().size() > 6)
        unsupported("leaf attachment directions");
    std::vector<Direction> choices;
    for (const auto& dir : directions.items()) {
        if (dir.kind() != Kind::string) unsupported("leaf attachment direction");
        choices.push_back(direction(dir.as_string()));
    }
    int xz = integer(data, "exclusion_radius_xz", 0, 16);
    int y = integer(data, "exclusion_radius_y", 0, 16);
    int clear = integer(data, "required_empty_blocks", 1, 16);
    return [material = std::move(material), choices, xz, y, clear, probability = chance(data)](Growth& g) {
        auto candidates = g.leaves;
        permute(g.rng, candidates);
        std::vector<Site> taken;
        for (auto p : candidates) {
            const auto dir = choices[g.rng.below(static_cast<int>(choices.size()))];
            const auto q = p.relative(dir);
            if (std::ranges::any_of(taken, [&](Site prior) {
                g.view.consume();
                return std::abs(prior.x - q.x) <= xz && std::abs(prior.z - q.z) <= xz &&
                       std::abs(prior.y - q.y) <= y;
            }) || g.rng.unit() >= probability) continue;
            int n = 1;
            while (n <= clear && g.view.at(p.relative(dir, n)).air) ++n;
            if (n <= clear || !g.view.inside(q)) continue;
            g.view.put(q, material(g.rng, q));
            taken.push_back(q);
        }
    };
}

Decorator ground(State replacement) {
    return [material = std::move(replacement)](Growth& g) {
        const auto& bases = g.roots.empty() ? g.logs : g.roots;
        if (bases.empty()) return;
        auto patch = [&](Site p) {
            for (int dx = -2; dx <= 2; ++dx)
                for (int dz = -2; dz <= 2; ++dz) {
                    if (std::abs(dx) == 2 && std::abs(dz) == 2) continue;
                    for (int y = 2; y >= -3; --y) {
                        auto q = shift(p, dx, y, dz);
                        if (soil(g.view.at(q).name)) {
                            g.view.put(q, material(g.rng, q));
                            break;
                        }
                        if (y < 0 && !g.view.at(q).air) break;
                    }
                }
        };
        for (auto base : bases) {
            if (base.y != bases.front().y) break;
            // The second patch is east of the first in tree_spruce_four.
            for (int i : {-1, 2})
                for (int j : {-1, 2}) patch(g.view.growth ? shift(base, j, 0, i) : shift(base, i, 0, j));
            for (int i = 0; i < 5; ++i) {
                const int n = g.rng.below(64), dx = n % 8, dz = n / 8;
                if (!dx || dx == 7 || !dz || dz == 7) patch(shift(base, dx - 3, 0, dz - 3));
            }
        }
    };
}

Decorator litter(const Compiler& c, const Json& data) {
    fields(data, 5);
    auto material = c.palette(field(data, "block_state_provider"));
    const auto tries = integer(data, "tries", 1, 4096);
    const auto radius = integer(data, "radius", 0, 16);
    const auto height = integer(data, "height", 0, 16);
    return [material = std::move(material), tries, radius, height](Growth& g) {
        if (g.logs.empty()) return;
        const auto first = g.logs.front();
        std::map<std::pair<int, int>, int> tops;
        for (int i = 0; i < tries; ++i) {
            g.view.consume();
            const auto side = [&] { return g.rng.below(radius * 2 + 1) - radius; };
            const Site p{first.x + side(), first.y + g.rng.below(height * 2 + 1) - height, first.z + side()};
            if (!g.view.inside(p) || !g.view.at(p).air || !g.view.at(up(p, -1)).solid) continue;
            auto [it, added] = tops.try_emplace({p.x, p.z}, 0);
            if (added) it->second = g.view.top(p, Surface::no_leaves);
            if (it->second == p.y) g.view.put(p, material(g.rng, p));
        }
    };
}

Decorator pale(const Compiler& c, const Json& data, const Mask& eligible, int depth) {
    fields(data, 4);
    auto base = c.block("minecraft:pale_hanging_moss");
    auto tip = c.plan.materials.alter(base, "tip", "true");
    auto tail = c.plan.materials.alter(base, "tip", "false");
    const auto floor = chance(data, "ground_probability");
    const auto leaves = chance(data, "leaves_probability");
    const auto trunk = chance(data, "trunk_probability");
    auto patch = c.configured(c.resource("worldgen/configured_feature", "minecraft:pale_moss_patch"), eligible, depth + 1);
    return [tip, tail, floor, leaves, trunk, patch = std::move(patch)](Growth& g) {
        if (!g.logs.empty() && g.rng.unit() < floor) patch(g.view, g.logs.front(), g.rng);
        const auto hang = [&](Site p, float frequency) {
            if (g.rng.unit() >= frequency) return;
            p = up(p, -1);
            while (g.view.inside(p) && g.view.at(p).air) {
                const auto next = up(p, -1);
                if (g.rng.unit() >= .5f || !g.view.inside(next) || !g.view.at(next).air) {
                    g.view.put(p, tip);
                    break;
                }
                g.view.put(p, tail);
                p = next;
            }
        };
        for (auto p : g.logs) hang(p, trunk);
        for (auto p : g.leaves) hang(p, leaves);
    };
}
} // namespace

Decorator decoration(const Compiler& c, const Json& data, const Mask& eligible, int depth) {
    const auto& id = text(data, "type");
    if (id == "minecraft:attached_to_leaves") return attachments(c, data);
    if (id == "minecraft:place_on_ground") return litter(c, data);
    if (id == "minecraft:pale_moss") return pale(c, data, eligible, depth);
    if (id == "minecraft:trunk_vine") {
        fields(data, 1);
        return vine(c, false, 0);
    }
    fields(data, 2);
    if (id == "minecraft:alter_ground") return ground(c.palette(field(data, "provider")));
    if (id == "minecraft:beehive") return nest(c, chance(data));
    if (id == "minecraft:creaking_heart") return heart(c, chance(data));
    if (id == "minecraft:leave_vine") return vine(c, true, chance(data));
    if (id == "minecraft:cocoa") return cocoa(c, chance(data));
    unsupported(id);
}
} // namespace circuit::server::features::trees
