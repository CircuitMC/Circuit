// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"

namespace circuit::server::features::trees {
Crown crown(const Json& node) {
    const auto& id = text(node, "type");
    Crown c;
    c.radius = provider(field(node, "radius"), 0, 16);
    c.offset = provider(field(node, "offset"), 0, 16);
    if (id == "minecraft:acacia_foliage_placer" || id == "minecraft:dark_oak_foliage_placer") {
        fields(node, 3);
        c.kind = id == "minecraft:acacia_foliage_placer" ? Form::acacia : Form::dark;
    } else if (id == "minecraft:random_spread_foliage_placer") {
        fields(node, 5);
        c.kind = Form::spread;
        c.height = provider(field(node, "foliage_height"), 1, 512);
        c.attempts = integer(node, "leaf_placement_attempts", 0, 256);
    } else if (id == "minecraft:cherry_foliage_placer") {
        fields(node, 8);
        c.kind = Form::cherry;
        c.height = provider(field(node, "height"), 4, 16);
        c.wide = chance(node, "wide_bottom_layer_hole_chance");
        c.gap = chance(node, "corner_hole_chance");
        c.hanging = chance(node, "hanging_leaves_chance");
        c.extension = chance(node, "hanging_leaves_extension_chance");
    } else if (id == "minecraft:spruce_foliage_placer") {
        fields(node, 4);
        c.kind = Form::spruce;
        c.height = provider(field(node, "trunk_height"), 0, 24);
    } else if (id == "minecraft:mega_pine_foliage_placer") {
        fields(node, 4);
        c.kind = Form::mega;
        c.height = provider(field(node, "crown_height"), 0, 24);
    } else {
        fields(node, 4);
        if (id == "minecraft:blob_foliage_placer") c.kind = Form::blob;
        else if (id == "minecraft:bush_foliage_placer") c.kind = Form::bush;
        else if (id == "minecraft:fancy_foliage_placer") c.kind = Form::fancy;
        else if (id == "minecraft:jungle_foliage_placer") c.kind = Form::jungle;
        else if (id == "minecraft:pine_foliage_placer") c.kind = Form::pine;
        else unsupported(id);
        c.height = provider(field(node, "height"), 0, c.kind == Form::pine ? 24 : 16);
    }
    return c;
}

namespace {

bool skip(Growth& g, Form kind, int x, int z, int y, int r, bool both) {
    const bool corner = x == r && z == r;
    switch (kind) {
    case Form::blob: return corner && (g.rng.below(2) == 0 || y == 0);
    case Form::bush: return corner && !g.rng.below(2);
    case Form::fancy: return (x + .5) * (x + .5) + (z + .5) * (z + .5) > r * r;
    case Form::spruce:
    case Form::pine: return corner && r > 0;
    case Form::jungle:
    case Form::mega: return x + z >= 7 || x * x + z * z > r * r;
    case Form::acacia: return y == 0 ? x + z > 2 : corner && r > 0;
    case Form::dark:
        // A branch's small crown keeps the corners of its upper row
        // (tree_square_order and tree_square_pick).
        if (!both) return corner && r > 0 && !(g.view.plan.official && y == 0);
        if (y == 1) return x + z > 2;
        if (y == -1) return corner;
        return false;
    case Form::cherry:
        if (y == -1 && (x == r || z == r) && g.rng.unit() < g.tree.cap.wide) return true;
        if (r <= 2) return corner && g.rng.unit() < g.tree.cap.gap;
        if (g.view.plan.official) return corner || (x + z > 2 * r - 2 && g.rng.unit() < g.tree.cap.gap);
        if (corner || x + z > 2 * r - 2) return true;
        return x + z == 2 * r - 2 && g.rng.unit() < g.tree.cap.gap;
    case Form::spread: break;
    }
    return false;
}

void pendant(Growth& g, Site p) {
    const auto& c = g.tree.cap;
    if (!g.view.at(p).leaves || g.rng.unit() >= c.hanging || !g.leaf(up(p, -1))) return;
    if (g.rng.unit() < c.extension) g.leaf(up(p, -2));
}

// Hangs leaves below the rim of a cherry's lower rows (five trees recorded on
// the official 1.21.8 server: every leaf and draw). The rim is walked once
// around, each side up to its last corner. A leaf 7 or more steps from the
// block below the crown is refused without a draw, and one that is there
// already counts as placed.
void fringe(Growth& g, Site center, Site below, int r) {
    const auto& c = g.tree.cap;
    const auto hang = [&](Site p, float chance) {
        if (std::abs(p.x - below.x) + std::abs(p.y - below.y) + std::abs(p.z - below.z) >= 7) return false;
        return g.rng.unit() < chance && (g.leaf(p) || (g.view.inside(p) && g.view.at(p).leaves));
    };
    const auto side = [&](Site corner, int dx, int dz) {
        for (int i = 0; i < 2 * r; ++i) {
            const auto p = shift(corner, i * dx, 0, i * dz);
            // Only from its own leaves, not those of a tree beside it (tree_random_cherry).
            if (std::ranges::find(g.leaves, p) != g.leaves.end() && hang(up(p, -1), c.hanging)) (void)hang(up(p, -2), c.extension);
        }
    };
    side(shift(center, r, 0, r), 0, -1);
    side(shift(center, -r, 0, r), 1, 0);
    side(shift(center, -r, 0, -r), 0, 1);
    side(shift(center, r, 0, -r), -1, 0);
}

} // namespace

void Growth::crown(Tip tip) {
    const auto& c = tree.cap;
    const int offset = c.offset(rng);
    const int radius = this->radius + tip.adjust;
    const int width = tip.wide ? 1 : 0;
    const auto row = [&](int y, int r, bool hanging = false) {
        if (r < 0) return;
        const auto center = up(tip.p, y);
        for (int x = -r; x <= r + width; ++x)
            for (int z = -r; z <= r + width; ++z) {
                view.consume();
                const int dx = std::min(std::abs(x), std::abs(x - width));
                const int dz = std::min(std::abs(z), std::abs(z - width));
                // The widest row of a dark oak's crown loses its corners by
                // positions counted from the north-west; the row below keeps
                // them (dark and pale oaks recorded on 1.21.8 and 1.21.4).
                const bool cut = view.plan.official && c.kind == Form::dark && tip.wide && y < 1 ?
                    y == 0 && (x == -r || x >= r) && (z == -r || z >= r) :
                    skip(*this, c.kind, dx, dz, y, r, tip.wide);
                if (!cut) leaf(shift(center, x, 0, z));
            }
        if (hanging && view.plan.official) fringe(*this, center, up(tip.p, -1), r);
        else if (hanging) {
            for (int i = -r; i < r; ++i) {
                pendant(*this, shift(center, i, 0, -r));
                pendant(*this, shift(center, r, 0, i));
                pendant(*this, shift(center, -i, 0, r));
                pendant(*this, shift(center, -r, 0, -i));
            }
        }
    };
    switch (c.kind) {
    case Form::blob:
        for (int y = offset; y >= offset - depth; --y) row(y, std::max(radius - 1 - y / 2, 0));
        break;
    case Form::bush:
        for (int i = 0; i <= depth; ++i) row(offset - i, radius - i);
        break;
    case Form::fancy:
        for (int i = 0; i <= depth; ++i) row(offset - i, radius + int(i != 0 && i != depth));
        break;
    case Form::acacia:
        row(offset - 1, radius + 1);
        // Only the main fork writes a smaller square before its upper rim.
        if (tree.stem.kind != Stem::fork || !tip.adjust) row(offset, radius - 1);
        row(offset, radius);
        break;
    case Form::dark:
        if (tip.wide) {
            row(offset - 1, radius + 2);
            row(offset, radius + 3);
            row(offset + 1, radius + 2);
            if (rng.below(2)) row(offset + 2, radius);
        } else {
            row(offset - 1, radius + 2);
            row(offset, radius + 1);
        }
        break;
    case Form::spruce: {
        int r = rng.below(2), reset = 0, limit = 1;
        for (int y = offset; y >= -depth; --y) {
            row(y, r);
            if (r >= limit) {
                r = reset;
                reset = 1;
                limit = std::min(radius, limit + 1);
            } else ++r;
        }
        break;
    }
    case Form::pine: {
        int r = 0;
        for (int i = 0; i <= depth; ++i) {
            row(offset - i, r);
            if (i + 1 == depth && r > 0) --r;
            else if (r < radius) ++r;
        }
        break;
    }
    case Form::mega: {
        int previous = -1;
        for (int y = -depth; y <= offset; ++y) {
            int r = radius + static_cast<int>(std::floor(-y * 3.5f / std::max(1, depth)));
            row(y, r + int(y < 0 && r == previous && ((tip.p.y + y) & 1) == 0));
            previous = r;
        }
        break;
    }
    case Form::jungle: {
        const int n = tip.wide ? depth : 1 + rng.below(2);
        for (int i = 0; i <= n; ++i) row(offset - i, radius + 1 + i);
        break;
    }
    case Form::spread:
        for (int i = 0; i < c.attempts; ++i) {
            view.consume();
            leaf(rng.offset(tip.p, std::max(radius - 1, 0), depth - 1));
        }
        break;
    case Form::cherry: {
        const int r = radius - 1;
        row(offset + depth - 3, r - 2);
        row(offset + depth - 4, r - 1);
        for (int i = depth - 5; i >= 0; --i) row(offset + i, r);
        row(offset - 1, r, true);
        row(offset - 2, r - 1, true);
        break;
    }
    }
}

} // namespace circuit::server::features::trees
