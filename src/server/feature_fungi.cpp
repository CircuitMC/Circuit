// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"

namespace circuit::server::features {
namespace {
using namespace trees;
struct Vine {
    Slot plant;
    std::array<Slot, 9> tips{};
    int step;
    Vine(const Compiler& c, bool down)
        : plant(c.block(down ? "minecraft:weeping_vines_plant" : "minecraft:twisting_vines_plant")),
          step(down ? -1 : 1) {
        const auto base = c.block(down ? "minecraft:weeping_vines" : "minecraft:twisting_vines");
        for (int i = 0; i < 9; ++i) tips[i] = c.plan.materials.alter(base, "age", std::to_string(i + 17));
    }
    enum class Age { any, first, late };
    bool grow(Window& view, Site p, Stream& random, int n, Age age = Age::any) const {
        for (int i = 0; i <= n && view.inside(p) && view.at(p).air; ++i) {
            auto next = up(p, step);
            if (i == n || !view.inside(next) || !view.at(next).air)
                return view.put(p, tips[age == Age::late ? 6 + random.below(3) : random.below(age == Age::first ? 2 : 9)]);
            view.put(p, plant);
            p = next;
        }
        return false;
    }
};

bool red_roof(const Material& m) { return m.name == "netherrack" || m.name == "nether_wart_block"; }

Action weeping(const Compiler& c) {
    // Material registration order is part of a compact column's digest.
    const Vine vine(c, true);
    const auto wart = c.block("minecraft:nether_wart_block");
    return [vine, wart](Window& view, Site p, Stream& random) {
        if (!view.at(p).air || !red_roof(view.at(up(p)))) return false;
        view.put(p, wart);
        for (int i = 0; i < 200; ++i) {
            const auto q = random.offset(p, 5, 1);
            if (!view.at(q).air) continue;
            int contacts{};
            for (auto dir : contracts::all_directions)
                contacts += red_roof(view.at(q.relative(dir)));
            if (contacts == 1) view.put(q, wart);
        }
        for (int i = 0; i < 100; ++i) {
            const auto q = random.offset(p, 7, 1);
            if (!view.at(q).air || !red_roof(view.at(up(q)))) continue;
            int n = 1 + random.below(8);
            if (!random.below(6)) n *= 2;
            if (!random.below(5)) n = 1;
            vine.grow(view, q, random, n);
        }
        return true;
    };
}

Action twisting(const Compiler& c, const Json& data) {
    fields(data, 3);
    const int width = integer(data, "spread_width", 1, 64);
    const int height = integer(data, "spread_height", 1, 128);
    const int length = integer(data, "max_height", 1, 128);
    return [width, height, length, vine = Vine(c, false)](Window& view, Site p, Stream& random) {
        const auto can_grow = [&](Site at) {
            const auto name = view.at(up(at, -1)).name;
            return view.inside(at) && view.at(at).air &&
                   (name == "netherrack" || name == "warped_nylium" || name == "warped_wart_block");
        };
        if (!can_grow(p)) return false;
        for (int i = 0; i < width * width; ++i) {
            view.consume();
            Site q{p.x + random.below(2 * width + 1) - width, p.y + random.below(2 * height + 1) - height,
                   p.z + random.below(2 * width + 1) - width};
            while (view.inside(q) && view.at(q).air) {
                view.consume();
                q = up(q, -1);
            }
            q = up(q);
            if (!can_grow(q)) continue;
            int n = 1 + random.below(length);
            if (!random.below(6)) n *= 2;
            if (!random.below(5)) n = 1;
            vine.grow(view, q, random, n);
        }
        return true;
    };
}

Action cover(const Compiler& c, const Json& data) {
    fields(data, 3);
    auto state = c.palette(field(data, "state_provider"));
    const int width = integer(data, "spread_width", 1, 128);
    const int height = integer(data, "spread_height", 1, 128);
    return [width, height, state = std::move(state)](Window& view, Site p, Stream& random) {
        if (!view.inside(up(p)) || !view.at(up(p, -1)).name.ends_with("_nylium")) return false;
        bool changed{};
        for (int i = 0; i < width * width; ++i) {
            view.consume();
            auto q = random.offset(p, width - 1, height - 1);
            auto slot = state(random, q);
            const auto& m = view.plan.materials[slot];
            if (view.inside(q) && view.at(q).air && survives(view, q, m.name))
                changed |= view.put(q, slot);
        }
        return changed;
    };
}

// A huge fungus (52 of them recorded on the official 1.21.8 server, planted
// and placed: every cell, vine age and draw). Each row of the hat draws how
// near the top it narrows, a hat more than 8 deep starts one wider, every cap
// block draws for a vine whether or not the kind has any, and the vines end at
// an age of 23 to 25. Generator revisions before `official` keep what they made.
struct Fungus {
    Slot floor, stem, cap, lantern;
    bool planted;
    Predicate replace;
    std::optional<Vine> vines;

    void drip(Window& view, Site q, Stream& r) const {
        q = up(q, -1);
        if (!vines || !view.at(q).air) return;
        int n = 1 + r.below(5);
        if (!r.below(7)) n *= 2;
        vines->grow(view, q, r, n, view.plan.official ? Vine::Age::late : Vine::Age::first);
    }

    bool run(Window& view, Site p, Stream& r) const {
        if (!view.inside(p) || view.at(up(p, -1)).name != view.plan.materials[floor].name) return false;
        int h = 4 + r.below(10);
        if (!r.below(12)) h *= 2;
        if (!planted && !view.inside(up(p, h + 1))) return false;
        const bool thick = !planted && r.unit() < .06f;
        const int width = thick ? 1 : 0;
        view.put(p, 0);
        for (int x = -width; x <= width; ++x)
            for (int z = -width; z <= width; ++z)
                for (int y = 0; y < h; ++y) {
                    auto q = shift(p, x, y, z);
                    if ((!view.at(q).replaceable && !replace(view, q)) || (x && z && r.unit() >= .1f)) continue;
                    view.put(q, stem);
                }
        const int depth = std::min(5 + r.below(1 + h / 3), h);
        const int start = h - depth;
        const bool official = view.plan.official;
        for (int y = start; y <= h; ++y) {
            const int dist = h - y;
            const bool narrow = official ? dist <= r.below(3) : dist <= 1;
            const int radius = width + ((official ? depth : h) > 8 && y < start + 4 ? 3 : narrow ? 1 : 2);
            for (int x = -radius; x <= radius; ++x)
                for (int z = -radius; z <= radius; ++z) {
                    const bool side_x = std::abs(x) == radius, side_z = std::abs(z) == radius;
                    const bool rim = side_x || side_z;
                    auto q = shift(p, x, y, z);
                    if (!view.at(q).replaceable) continue;
                    if (y < start + 3) {
                        if (!rim) continue;
                        if (view.get(up(q, -1)) == cap) view.put(q, cap);
                        else if (r.unit() < .15f) {
                            view.put(q, cap);
                            if (vines && !r.below(11)) drip(view, q, r);
                        }
                        continue;
                    }
                    const bool inner = y < h && !rim;
                    const bool corner = side_x && side_z;
                    const float light = inner ? .1f : corner ? .01f : .0005f;
                    const float density = inner ? .2f : corner ? .7f : .98f;
                    if (r.unit() < light) view.put(q, lantern);
                    else if (r.unit() < density) {
                        view.put(q, cap);
                        if ((vines || official) && r.unit() < (inner ? .1f : corner ? .083f : .07f)) drip(view, q, r);
                    }
                }
        }
        return true;
    }
};

Action huge(const Compiler& c, const Json& data) {
    fields(data, 6);
    const auto& planted = field(data, "planted");
    if (planted.kind() != Kind::boolean) unsupported("fungus planted flag");
    Fungus f{c.state(field(data, "valid_base_block")), c.state(field(data, "stem_state")),
             c.state(field(data, "hat_state")), c.state(field(data, "decor_state")), planted.as_bool(),
             c.predicate(field(data, "replaceable_blocks")), {}};
    if (c.plan.materials[f.cap].name == "nether_wart_block") f.vines.emplace(c, true);
    return [f = std::move(f)](Window& v, Site p, Stream& random) { return f.run(v, p, random); };
}
} // namespace

Action Compiler::fungi(std::string_view id, const Json& data) const {
    if (id == "minecraft:huge_fungus") return huge(*this, data);
    if (id == "minecraft:nether_forest_vegetation") return cover(*this, data);
    if (id == "minecraft:twisting_vines") return twisting(*this, data);
    if (id == "minecraft:weeping_vines" && data.members().empty()) return weeping(*this);
    return {};
}
} // namespace circuit::server::features
