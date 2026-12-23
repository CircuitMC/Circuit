// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/catalyst.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace circuit::gameplay::catalyst {

// Adapters decide which states are eligible. In particular the generation
// and live replacement tags differ, as do their fluid and update queues.
struct Cell {
    bool open{}, water{}, replaceable{}, solid{}, sculk{}, vein{}, growth{};
    std::uint8_t faces{};
};

inline void seed(Cursors& records, contracts::BlockPos p, int amount) {
    while (amount > 0 && records.size() < 32) {
        const auto size = static_cast<std::uint16_t>(std::min(amount, 1000));
        records.push_back({p, size, 0, 1, {}});
        amount -= size;
    }
}

namespace spread {
using contracts::BlockPos;
using contracts::Direction;
using contracts::all_directions;
using contracts::opposite;

inline constexpr unsigned bit(Direction d) { return 1U << std::to_underlying(d); }

template<class Access, class List>
void shuffle(Access& a, List& order) {
    for (int i = static_cast<int>(order.size()); i > 1; --i)
        std::swap(order[i - 1], order[a.below(i)]);
}

inline constexpr auto steps = [] {
    std::array<BlockPos, 18> edges{};
    int n = 0;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const int length = x*x + y*y + z*z;
                if (length == 1 || length == 2) edges[n++] = {x,y,z};
            }
    return edges;
}();

template<class Access>
bool feed(Access& a, BlockPos p, Cell c) {
    for (auto d : all_directions)
        if ((c.faces & bit(d)) && a.cell(p.relative(d)).replaceable) return true;
    return false;
}

// A charge can move one cell, or pass an open edge between two cells.
// Never pass a sealed diagonal or a three-axis corner.
template<class Access>
std::optional<BlockPos> next(Access& a, BlockPos p) {
    auto order = steps;
    shuffle(a, order);
    std::optional<BlockPos> fallback{};
    for (const auto& delta : order) {
        const BlockPos q{p.x + delta.x, p.y + delta.y, p.z + delta.z};
        const auto target = a.cell(q);
        if (!target.sculk && !target.vein) continue;
        if (delta.x*delta.x + delta.y*delta.y + delta.z*delta.z == 2) {
            const auto first = delta.x ? BlockPos{p.x + delta.x, p.y, p.z}
                                       : BlockPos{p.x, p.y + delta.y, p.z};
            const auto last = delta.z ? BlockPos{p.x, p.y, p.z + delta.z}
                                      : BlockPos{p.x, p.y + delta.y, p.z};
            if (a.cell(first).solid && a.cell(last).solid) continue;
        }
        if (target.vein && feed(a, q, target)) return q;
        fallback = q;
    }
    return fallback;
}

template<class Access>
void trim(Access& a, BlockPos p) {
    const auto current = a.cell(p);
    if (!current.vein) return;
    unsigned keep = current.faces;
    for (auto d : all_directions)
        if ((keep & bit(d)) && a.cell(p.relative(d)).sculk) keep &= ~bit(d);
    if (keep != current.faces) a.trim(p, static_cast<std::uint8_t>(keep));
}

template<class Access>
bool extend(Access& a, BlockPos p, unsigned faces, bool along) {
    bool changed = false;
    // Propagation visits *all* faces. Draw only when choosing which
    // one to consume, never for the deterministic coating pass.
    for (auto d : all_directions) {
        if (!(faces & bit(d))) continue;
        for (auto to : all_directions) {
            if (to == d || to == opposite(d)) continue;
            if (a.attach(p, to)) {
                changed = true;
                continue;
            }
            if (!along) continue;
            const auto edge = p.relative(to);
            if (a.attach(edge, d)) changed = true;
            else if (!a.cell(edge).solid && a.attach(edge.relative(d), opposite(to))) changed = true;
        }
    }
    return changed;
}

template<class Access>
void use_vein(Access& a, Cursor& c, Cell cell, bool enabled, bool generation) {
    if (enabled) {
        auto order = all_directions;
        shuffle(a, order);
        for (auto d : order) {
            if (!(cell.faces & bit(d))) continue;
            const auto target = c.pos.relative(d);
            if (!a.cell(target).replaceable || !a.convert(target)) continue;
            extend(a, target, 63, true);
            for (auto neighbor : all_directions) trim(a, target.relative(neighbor));
            --c.charge;
            return;
        }
    }
    if (!a.below(generation ? 5 : 10)) c.charge /= 2;
}

template<class Access>
void use_sculk(Access& a, Cursor& c, BlockPos root, bool generation) {
    const int chance = generation ? 5 : 10;
    if (a.below(chance)) return;
    const double dx = double(c.pos.x) - root.x, dy = double(c.pos.y) - root.y, dz = double(c.pos.z) - root.z;
    const double distance = std::sqrt(dx*dx + dy*dy + dz*dz);
    const int radius = generation ? 1 : 4;
    const auto target = c.pos.relative(Direction::up);
    if (distance > radius && a.cell(target).open) {
        unsigned count = 0;
        for (int x = -4; x <= 4 && count <= 2; ++x)
            for (int z = -4; z <= 4; ++z)
                for (int y = 0; y <= 2; ++y)
                    count += a.cell({c.pos.x+x, c.pos.y+y, c.pos.z+z}).growth;
        if (count <= 2) {
            const int cost = generation ? 50 : 10;
            if (a.below(cost) < c.charge) a.grow(target, !a.below(11));
            c.charge = static_cast<std::uint16_t>(std::max(0, int(c.charge) - cost));
            return;
        }
    }
    if (!a.below(chance)) {
        const double excess = std::max(0., distance - radius);
        const double scale = std::min(1., excess / (24. - radius));
        const int loss = distance <= radius ? 1 : std::max(1, int(.5 * c.charge * scale*scale));
        c.charge = static_cast<std::uint16_t>(std::max(0, int(c.charge) - loss));
    }
}

template<class Access>
void step(Access& a, Cursor& c, BlockPos root, bool generation, bool enabled) {
    if (c.update_delay) { --c.update_delay; return; }
    auto cell = a.cell(c.pos);
    if (enabled) {
        bool modified = false;
        if (cell.vein || cell.sculk)
            modified = extend(a, c.pos, cell.sculk ? 63 : cell.faces, true);
        else if (cell.open) {
            for (auto d : all_directions)
                if (!c.faces || !*c.faces || (*c.faces & bit(d))) modified |= a.attach(c.pos, d);
        }
        if (modified) {
            cell = a.cell(c.pos);
            if constexpr (requires { a.sound(c.pos); }) a.sound(c.pos);
        }
    }
    // Independent charges may reach one vein on the same turn. Its
    // support can change between their turns, but the later charge still
    // tries its remembered faces before it chooses another position.
    if (enabled && cell.open && !cell.vein && c.faces && *c.faces) {
        cell.vein = true;
        cell.faces = *c.faces;
    }
    if (cell.vein) use_vein(a, c, cell, enabled, generation);
    else if (cell.sculk) use_sculk(a, c, root, generation);
    else if (!c.decay_delay) c.charge = 0;
    if (!c.charge) { trim(a, c.pos); return; }
    if (const auto to = next(a, c.pos)) {
        trim(a, c.pos);
        c.pos = *to;
        if (generation) {
            const auto dx = double(c.pos.x) - root.x, dz = double(c.pos.z) - root.z;
            if (dx*dx + dz*dz >= 225.) { c.charge = 0; return; }
        }
    }
    const auto end = a.cell(c.pos);
    if (end.vein || end.sculk) c.faces = end.faces;
    c.decay_delay = cell.sculk || cell.vein ? 1 : (c.decay_delay ? c.decay_delay - 1 : 0);
    c.update_delay = 1;
}
} // namespace spread

// Generation keeps charges independent. Live cursors sharing a position
// merge up to the single-cursor limit, retaining the earlier wake-up.
template<class Access>
void advance(Access& a, contracts::BlockPos root, Cursors& cursors, bool worldgen, bool spread) {
    std::size_t retained = 0;
    // Each live position has one representative, the earliest smallest
    // cursor if a single record cannot hold the total. Later merges add
    // to that record without changing its facings.
    std::array<std::size_t,32> representatives{};
    std::array<int,32> totals{};
    std::size_t positions = 0;
    for (auto c : cursors) {
        spread::step(a, c, root, worldgen, spread);
        if (!c.charge) {
            if constexpr (requires { a.change(c.pos, 0, std::uint8_t{}); })
                a.change(c.pos, 0, std::uint8_t{});
            continue;
        }
        if (!worldgen) {
            std::size_t i = 0;
            while (i < positions && cursors[representatives[i]].pos != c.pos) ++i;
            totals.at(i) += c.charge;
            if (i == positions) representatives[positions++] = retained;
            else {
                auto& other = cursors[representatives[i]];
                if (other.charge + c.charge <= 1000) {
                    other.charge += c.charge;
                    other.update_delay = std::min(other.update_delay, c.update_delay);
                    continue;
                }
                if (c.charge < other.charge) representatives[i] = retained;
            }
        }
        cursors[retained++] = c;
    }
    cursors.resize(retained);
    if constexpr (requires { a.change(root, 0, std::uint8_t{}); }) {
        for (std::size_t i = 0; i < positions; ++i) {
            const auto& c = cursors[representatives[i]];
            if (c.faces) a.change(c.pos, totals[i], *c.faces);
        }
    }
}
} // namespace circuit::gameplay::catalyst
