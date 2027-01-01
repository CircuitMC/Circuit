// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <algorithm>
#include <array>

namespace circuit::server::features {
namespace {
using namespace trees;

Action glowstone(Slot glow) {
    return [glow](Window& view, Site p, Stream& rng) {
        auto roof = view.at(up(p)).name;
        if (!view.at(p).air || (roof != "netherrack" && roof != "basalt" && roof != "blackstone")) return false;
        if (!view.put(p, glow)) return false;
        for (int i = 0; i < 1500; ++i) {
            view.consume();
            const Site q{p.x + rng.difference(7), p.y - rng.below(12), p.z + rng.difference(7)};
            if (!view.at(q).air) continue;
            unsigned neighbours{};
            for (auto dir : contracts::all_directions) {
                neighbours += view.get(q.relative(dir)) == glow;
                if (neighbours > 1) break;
            }
            if (neighbours == 1) view.put(q, glow);
        }
        return true;
    };
}

Action blobs(const Compiler& c, const Json& data) {
    fields(data, 3);
    auto radius = provider(field(data, "radius"), 0, 32);
    const auto replace = c.plan.materials[c.state(field(data, "target"))].name;
    const auto material = c.state(field(data, "state"));
    return [radius = std::move(radius), replace, material](Window& view, Site p, Stream& rng) {
        p.y = std::clamp(p.y, view.plan.shape.min_y + 1, view.plan.shape.min_y + view.plan.shape.height - 1);
        while (p.y > view.plan.shape.min_y + 1 && view.at(p).name != replace) --p.y;
        if (view.at(p).name != replace) return false;
        const int rx = radius(rng), ry = radius(rng), rz = radius(rng);
        const int reach = std::max({rx, ry, rz});
        bool changed{};
        for (int x = -rx; x <= rx; ++x)
            for (int y = -ry; y <= ry; ++y) {
                const int r = std::min(rz, reach - std::abs(x) - std::abs(y));
                for (int z = -r; z <= r; ++z) {
                    view.consume();
                    auto q = shift(p, x, y, z);
                    if (view.at(q).name == replace) changed |= view.put(q, material);
                }
            }
        return changed;
    };
}

Action pillar(Slot basalt) {
    return [basalt](Window& view, Site p, Stream& rng) {
        if (!view.inside(p) || !view.at(p).air || view.at(up(p)).air) return false;
        std::array<bool, 4> ribs{true, true, true, true};
        while (view.inside(p) && view.at(p).air) {
            view.put(p, basalt);
            for (int i = 0; i < 4; ++i) {
                if (!ribs[i]) continue;
                ribs[i] = rng.below(10) != 0;
                if (ribs[i]) view.put(p.relative(sides[i]), basalt);
            }
            p = up(p, -1);
        }
        if (!view.inside(p)) return true;
        p = up(p);
        for (auto dir : sides)
            if (rng.below(2)) view.put(p.relative(dir), basalt);
        for (int x = -3; x <= 3; ++x)
            for (int z = -3; z <= 3; ++z) {
                if (rng.below(10) >= 10 - std::abs(x) * std::abs(z)) continue;
                auto q = shift(p, x, 0, z);
                for (int y = 0; y < 3 && view.at(up(q, -1)).air; ++y) q = up(q, -1);
                if (!view.at(up(q, -1)).air) view.put(q, basalt);
            }
        return true;
    };
}

bool protected_block(std::string_view name) {
    return name == "bedrock" || name == "nether_bricks" || name == "nether_brick_fence" ||
           name == "nether_brick_stairs" || name == "nether_wart" || name == "chest" || name == "spawner";
}

bool magma_space(Window& view, Site q) {
    const auto& m = view.at(q);
    return view.inside(q) && (m.air || (m.lava && q.y <= view.plan.ground->sea_level()));
}

bool start(Window& view, Site q) {
    if (!magma_space(view, q)) return false;
    const auto& base = view.at(up(q, -1));
    return !base.air && !base.lava && !protected_block(base.name);
}

// `margin`: the cells that are looked at, the first included.
std::optional<Site> column_base(Window& view, Site q, int margin) {
    if (magma_space(view, q)) {
        for (int i = 0; i < margin && view.inside(q); ++i, q = up(q, -1)) {
            if (start(view, q)) return q;
            if (protected_block(view.at(q).name)) break;
        }
    } else {
        for (int i = 0; i < margin && view.inside(q); ++i, q = up(q)) {
            if (protected_block(view.at(q).name)) break;
            if (view.at(q).air) return q;
        }
    }
    return {};
}

Action basalt_columns(const Compiler& c, const Json& data) {
    fields(data, 2);
    auto height = provider(field(data, "height"), 1, 32);
    auto reach = provider(field(data, "reach"), 0, 8);
    // Recorded worlds with this feature alone: a flat cluster still draws for
    // its one layer, and a column is sought one cell less far.
    return [height = std::move(height), reach = std::move(reach), basalt = c.block("minecraft:basalt"), exact = c.plan.biomes.placement]
           (Window& view, Site p, Stream& rng) {
        if (!start(view, p)) return false;
        const int h = height(rng);
        const bool cluster = rng.unit() < .9f;
        const int radius = std::min(h, cluster ? 5 : 8);
        const int n = cluster ? 50 : 15;
        bool changed{};
        for (int i = 0; i < n; ++i) {
            const int dx = rng.below(2 * radius + 1) - radius;
            if (exact) rng.below(1);
            const int dz = rng.below(2 * radius + 1) - radius;
            const int remaining = h - std::abs(dx) - std::abs(dz);
            if (remaining < 0) continue;
            const int r = reach(rng);
            for (int z = -r; z <= r; ++z)
                for (int x = -r; x <= r; ++x) {
                    view.consume();
                    const int distance = std::abs(x) + std::abs(z);
                    auto at = column_base(view, shift(p, dx + x, 0, dz + z), exact ? distance : distance + 1);
                    if (!at) continue;
                    for (int y = 0; y <= remaining - distance / 2; ++y) {
                        const auto q = up(*at, y);
                        if (magma_space(view, q)) changed |= view.put(q, basalt);
                        else if (view.get(q) != basalt) break;
                    }
                }
        }
        return changed;
    };
}

Action delta(const Compiler& c, const Json& data) {
    fields(data, 4);
    auto size = provider(field(data, "size"), 0, 32);
    auto rim = provider(field(data, "rim_size"), 0, 32);
    const auto inside = c.state(field(data, "contents"));
    const auto border = c.state(field(data, "rim"));
    return [inside, border, size = std::move(size), rim = std::move(rim), exact = c.plan.biomes.placement](Window& view, Site p, Stream& r) {
        const bool ledge = r.unit() < .9f;
        if (exact) r.below(1); // recorded worlds with deltas alone
        const int dx = ledge ? rim(r) : 0, dz = ledge ? rim(r) : 0;
        const int rx = size(r), rz = size(r);
        const auto eligible = [&](Site q) {
            const auto& here = view.at(q);
            if (here.air || view.get(q) == inside || protected_block(here.name) || !view.at(up(q)).air ||
                view.at(up(q, -1)).air) return false;
            return std::ranges::none_of(sides, [&](Direction d) { return view.at(q.relative(d)).air; });
        };
        bool changed{};
        for (int layer = 0; layer <= std::max(rx, rz); ++layer)
            for (int x = -std::min(layer, rx); x <= std::min(layer, rx); ++x) {
                const int z = layer - std::abs(x);
                if (z > rz) continue;
                for (int sign : {1, -1}) {
                    if (!z && sign < 0) continue;
                    view.consume();
                    auto site = shift(p, x, 0, sign * z);
                    if (!eligible(site)) continue;
                    if (dx && dz) changed |= view.put(site, border);
                    const auto second = shift(site, dx, 0, dz);
                    if (eligible(second)) changed |= view.put(second, inside);
                }
            }
        return changed;
    };
}
} // namespace

Action Compiler::nether(std::string_view id, const Json& data) const {
    if (id == "minecraft:glowstone_blob" && data.members().empty()) return glowstone(block("minecraft:glowstone"));
    if (id == "minecraft:basalt_pillar" && data.members().empty()) return pillar(block("minecraft:basalt"));
    if (id == "minecraft:netherrack_replace_blobs") return blobs(*this, data);
    if (id == "minecraft:basalt_columns") return basalt_columns(*this, data);
    if (id == "minecraft:delta_feature") return delta(*this, data);
    return {};
}
} // namespace circuit::server::features
