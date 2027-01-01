// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <numbers>

namespace circuit::server::features::trees {
Branch branch(const Compiler& c, const Json& data) {
    Branch b;
    const auto& id = text(data, "type");
    b.base = integer(data, "base_height", 0, 32);
    b.spread = integer(data, "height_rand_a", 0, 24);
    b.extra = integer(data, "height_rand_b", 0, 24);
    if (id == "minecraft:bending_trunk_placer") {
        fields(data, 5u + bool(data.find("min_height_for_leaves")));
        b.kind = Stem::bend;
        b.bottom = data.find("min_height_for_leaves") ? integer(data, "min_height_for_leaves", 1, 512) : 1;
        b.length = provider(field(data, "bend_length"), 1, 64);
    } else if (id == "minecraft:upwards_branching_trunk_placer") {
        fields(data, 8);
        b.kind = Stem::upwards;
        b.length = provider(field(data, "extra_branch_length"), 0, 64);
        b.count = provider(field(data, "extra_branch_steps"), 1, 64);
        b.probability = chance(data, "place_branch_per_log_probability");
        b.through = c.names(field(data, "can_grow_through"));
    } else if (id == "minecraft:cherry_trunk_placer") {
        fields(data, 8);
        b.kind = Stem::cherry;
        b.count = provider(field(data, "branch_count"), 1, 3);
        b.length = provider(field(data, "branch_horizontal_length"), 2, 16);
        b.end = provider(field(data, "branch_end_offset_from_top"), -16, 16);
        const auto& start = object(data, "branch_start_offset_from_top", 2);
        b.low = integer(start, "min_inclusive", -16, -1);
        b.high = integer(start, "max_inclusive", b.low + 1, 0);
    } else {
        fields(data, 4);
        if (id == "minecraft:straight_trunk_placer") b.kind = Stem::straight;
        else if (id == "minecraft:giant_trunk_placer") b.kind = Stem::giant;
        else if (id == "minecraft:mega_jungle_trunk_placer") b.kind = Stem::jungle;
        else if (id == "minecraft:forking_trunk_placer") b.kind = Stem::fork;
        else if (id == "minecraft:dark_oak_trunk_placer") b.kind = Stem::dark;
        else if (id == "minecraft:fancy_trunk_placer") b.kind = Stem::fancy;
        else unsupported(id);
    }
    return b;
}

namespace {
constexpr auto circle = 2.f * std::numbers::pi_v<float>;

void giant(Growth& g) {
    for (int y = 0; y < g.height; ++y) {
        auto p = up(g.base, y);
        g.log(p);
        if (y == g.height - 1) break;
        g.log(shift(p, 1, 0, 0));
        g.log(shift(p, 1, 0, 1));
        g.log(shift(p, 0, 0, 1));
    }
    g.tip(up(g.base, g.height), 0, true);
    if (g.tree.stem.kind != Stem::jungle) return;
    int y = g.height - 3 - g.rng.below(4);
    // The lowest branch may start at half the height (tree_random_jungle).
    while (g.view.plan.official ? y >= g.height / 2 : y > g.height / 2) {
        const float angle = circle * g.rng.unit();
        Site end{};
        for (int i = 0; i < 5; ++i) {
            const int x = static_cast<int>(1.5f + i * std::cos(angle));
            const int z = static_cast<int>(1.5f + i * std::sin(angle));
            end = shift(g.base, x, y - 2 + i / 2, z);
            g.log(end);
        }
        g.tip(up(end), -2);
        y -= 2 + g.rng.below(4);
    }
}

void fork(Growth& g) {
    const auto main = g.side();
    const int bend = g.height - 1 - g.rng.below(4);
    int reach = 3 - g.rng.below(3);
    Site base = g.base;
    for (int y = 0; y < g.height; ++y) {
        if (y >= bend && reach-- > 0) base = base.relative(main);
        g.log(up(base, y));
    }
    g.tip(up(base, g.height));
    const auto second = g.side();
    if (second == main) return;
    int y = bend - 1 - g.rng.below(2);
    const int length = 1 + g.rng.below(3);
    base = g.base;
    std::optional<Site> last;
    for (int i = 0; i < length && y < g.height; ++i, ++y) {
        if (y < 1) continue;
        base = base.relative(second);
        if (g.log(up(base, y))) last = up(base, y + 1);
    }
    // In tree_acacia the second fork carries rows of radius 2 and 1,
    // one less than the main crown. Only sapling growth was recorded.
    if (last) g.tip(*last, g.view.growth && g.tree.cap.kind == Form::acacia ? -1 : 0);
}

void dark(Growth& g) {
    auto direction = g.side();
    int turn = g.height - g.rng.below(4);
    int length = 2 - g.rng.below(3);
    auto center = g.base;
    for (int y = 0; y < g.height; ++y) {
        if (y >= turn && length-- > 0) center = center.relative(direction);
        // Dark and pale saplings fill each trunk layer west to east first.
        for (int i = 0; i <= 1; ++i)
            for (int j = 0; j <= 1; ++j) g.log(g.view.growth ? shift(center, j, y, i) : shift(center, i, y, j));
    }
    g.tip(up(center, g.height - 1), 0, true);
    for (int x = -1; x <= 2; ++x)
        for (int z = -1; z <= 2; ++z) {
            if ((x == 0 || x == 1) && (z == 0 || z == 1)) continue;
            if (g.rng.below(3)) continue;
            const int n = 2 + g.rng.below(3);
            for (int i = 0; i < n; ++i) g.log(shift(g.base, x, g.height - 2 - i, z));
            // A branch bears its crown over itself, not beside the leaning
            // trunk (tree_square_order and tree_square_pick).
            g.tip(shift(g.view.plan.official ? g.base : center, x, g.height - 1, z));
        }
}

void bend(Growth& g) {
    auto dir = g.side();
    auto p = g.base;
    for (int y = 0; y < g.height; ++y) {
        if (y + 2 - g.rng.below(2) >= g.height) p = p.relative(dir);
        g.log(p);
        if (y >= g.tree.stem.bottom) g.tip(p);
        p = up(p);
    }
    int n = g.tree.stem.length(g.rng);
    for (int i = 0; i <= n; ++i) {
        g.log(p);
        g.tip(p);
        p = p.relative(dir);
    }
}

void upward(Growth& g) {
    const auto& b = g.tree.stem;
    for (int y = 0; y < g.height; ++y) {
        auto p = up(g.base, y);
        if (!g.log(p) || y + 1 == g.height || g.rng.unit() >= b.probability) continue;
        const auto dir = g.side();
        int i = b.length(g.rng);
        i = std::max(0, i - b.length(g.rng) - 1);
        int count = b.count(g.rng);
        auto last = p;
        // A branch climbs as many steps as the trunk is high, also past the
        // trunk's top (place_mangrove_blocked).
        const int base = g.view.plan.official ? 0 : y;
        for (; count > 0 && base + i < g.height; ++i, --count) {
            if (!i) continue;
            p = p.relative(dir);
            const auto at = up(p, i);
            if (g.log(at)) last = at;
            g.tip(at);
        }
        if (last.y > p.y) {
            g.tip(up(last));
            g.tip(up(last, -1));
        }
    }
    g.tip(up(g.base, g.height));
}

void cherry(Growth& g) {
    const auto& b = g.tree.stem;
    const int a = std::max(0, g.height - 1 + b.low + g.rng.below(b.high - b.low + 1));
    int second = std::max(0, g.height - 1 + b.low + g.rng.below(b.high - b.low));
    if (second >= a) ++second;
    const int count = b.count(g.rng);
    const int stem = count == 3 ? g.height : 1 + (count == 2 ? std::max(a, second) : a);
    for (int i = 0; i < stem; ++i) g.log(up(g.base, i));
    if (count == 3) g.tip(up(g.base, stem));
    const auto side = g.side();
    for (int j = 0; j < std::min(2, count); ++j) {
        const int start = j ? second : a;
        const auto dir = j ? contracts::opposite(side) : side;
        const char axis = contracts::offset(dir).dx ? 'x' : 'z';
        const int end = g.height - 1 + b.end(g.rng);
        const bool long_arm = count == 3 || start < stem - 1;
        const int length = b.length(g.rng) + int(long_arm);
        auto p = up(g.base, start);
        int left = length;
        for (int i = 0; i <= int(long_arm); ++i) {
            p = p.relative(dir);
            --left;
            g.log(p, axis);
        }
        int climb = end - start;
        while (left || climb) {
            const auto vertical = std::abs(climb);
            if (g.rng.unit() < static_cast<float>(vertical) / (vertical + left)) {
                int step = climb < 0 ? -1 : 1;
                p = up(p, step);
                climb -= step;
                g.log(p);
            } else {
                p = p.relative(dir);
                --left;
                g.log(p, axis);
            }
        }
        g.tip(up(p));
    }
}

void fancy(Growth& g) {
    const int h = g.height + 2;
    const int shaft = static_cast<int>(h * .618);
    const int count = std::max(1, static_cast<int>(1.382 + h * h / 169.));
    auto ray = [&](Site from, Site to, bool write) {
        int dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;
        const int steps = std::max({std::abs(dx), std::abs(dy), std::abs(dz), 1});
        for (int i = 0; i <= steps; ++i) {
            const auto step = [i, steps](int n) { return static_cast<int>(std::floor(.5f + i * (float(n) / steps))); };
            const auto p = shift(from, step(dx), step(dy), step(dz));
            if (!write && !g.open(p)) return false;
            if (write) {
                const int x = std::abs(p.x - from.x), z = std::abs(p.z - from.z);
                g.log(p, !x && !z ? 'y' : x >= z ? 'x' : 'z');
            }
        }
        return true;
    };
    std::vector<std::pair<Site, int>> shoots{{up(g.base, h - 5), shaft}};
    const auto mid = .5f * h;
    for (int y = h - 5; y >= .3f * h; --y) {
        const auto width = .5f * std::sqrt(std::max(0.f, mid * mid - (mid - y) * (mid - y)));
        for (int i = 0; i < count; ++i) {
            auto length = width * (g.rng.unit() + .328);
            auto angle = g.rng.unit() * circle;
            const auto x = static_cast<int>(std::floor(.5 + length * std::sin(angle)));
            const auto z = static_cast<int>(std::floor(.5 + length * std::cos(angle)));
            const auto end = shift(g.base, x, y - 1, z);
            const auto join = std::min(shaft, static_cast<int>(y - 1 - .381 * std::hypot(x, z)));
            if (join >= 0 && ray(end, up(end, 5), false) && ray(up(g.base, join), end, false))
                shoots.emplace_back(end, join);
        }
    }
    ray(g.base, up(g.base, shaft), true);
    for (const auto& [p, join] : shoots) {
        if (join < .2 * h) continue;
        ray(up(g.base, join), p, true);
        g.tip(p);
    }
}
} // namespace

void Growth::trunk() {
    const auto kind = tree.stem.kind;
    if (kind != Stem::upwards) earth(up(base, -1));
    if (kind == Stem::giant || kind == Stem::jungle || kind == Stem::dark) {
        earth(shift(base, 1, -1, 0));
        earth(shift(base, 1, -1, 1));
        earth(shift(base, 0, -1, 1));
    }
    switch (kind) {
    case Stem::giant:
    case Stem::jungle: giant(*this); break;
    case Stem::dark: dark(*this); break;
    case Stem::fork: fork(*this); break;
    case Stem::fancy: fancy(*this); break;
    case Stem::bend: bend(*this); break;
    case Stem::upwards: upward(*this); break;
    case Stem::cherry: cherry(*this); break;
    case Stem::straight:
        for (int y = 0; y < height; ++y) log(up(base, y));
        tip(up(base, height));
        break;
    }
}

} // namespace circuit::server::features::trees
