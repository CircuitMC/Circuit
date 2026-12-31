// SPDX-License-Identifier: AGPL-3.0-only
#include "path_search.hpp"
#include "recent_paths.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::gameplay::detail {
namespace {
using contracts::BlockPos;

struct WorldCells {
    RuleContext& ctx;
    PathCell operator()(BlockPos p) const {
        if (!contracts::within_border(p)) return {PathMatter::solid, PathMatter::clear, PathMatter::clear, 16};
        if (!ctx.world().contains_y(p.y)) return {};
        return path_cell(ctx.block(p), ctx.bundle());
    }
};
struct TestCells {
    const PathCells& read;
    PathCell operator()(BlockPos p) const { return read(p); }
};

enum class Room : std::uint8_t {
    unread,
    blocked,  // something in the way
    climb,    // blocked by something with a top to stand on
    open,     // room, but nothing to stand on
    stand,
    swim,
};
struct Cell {
    BlockPos at{};
    Room room{Room::unread};
    bool door{}, closed{}, wet{};
    std::int16_t cost{};
    float floor{}; // height of the floor above the bottom of the cell
    std::uint32_t parent{};
    double way{-1.}, length{}; // cost and blocks from the start; way < 0: not reached
    [[nodiscard]] bool holds() const noexcept { return room == Room::stand || room == Room::swim; }
};

// Cells by position. The storage stays with the thread from search to search;
// a stamp tells the entries of this one.
class Memo {
public:
    void clear() {
        cells_.clear();
        if (slots_.empty()) slots_.resize(1024);
        if (!++stamp_) {
            for (auto& s : slots_) s.stamp = 0;
            stamp_ = 1;
        }
    }
    [[nodiscard]] Cell& operator[](std::uint32_t i) { return cells_[i]; }
    // The entry of a position, added unread when it is new.
    std::uint32_t find(BlockPos p) {
        if (cells_.size() * 2 >= slots_.size()) grow();
        auto i = slot(p);
        for (; slots_[i].stamp == stamp_; i = (i + 1) & (slots_.size() - 1))
            if (cells_[slots_[i].index].at == p) return slots_[i].index;
        slots_[i] = {stamp_, static_cast<std::uint32_t>(cells_.size())};
        cells_.push_back({p});
        return slots_[i].index;
    }

private:
    struct Slot {
        std::uint32_t stamp{}, index{};
    };
    [[nodiscard]] std::size_t slot(BlockPos p) const noexcept {
        const auto h = static_cast<std::uint32_t>(p.x) * 73856093u ^ static_cast<std::uint32_t>(p.y) * 19349663u ^
                       static_cast<std::uint32_t>(p.z) * 83492791u;
        return (h ^ h >> 15) & (slots_.size() - 1);
    }
    void grow() {
        slots_.assign(slots_.size() * 2, {});
        stamp_ = 1;
        for (std::uint32_t n = 0; n < cells_.size(); ++n) {
            auto i = slot(cells_[n].at);
            while (slots_[i].stamp) i = (i + 1) & (slots_.size() - 1);
            slots_[i] = {stamp_, n};
        }
    }
    std::vector<Cell> cells_;
    std::vector<Slot> slots_;
    std::uint32_t stamp_{};
};

template <class Source, bool costs = true>
class Survey {
public:
    Survey(Source source, const PathBody& body, Memo& memo) : read_(source), body_(body), memo_(memo) { memo_.clear(); }

    bool missing{};

    std::uint32_t look(BlockPos p) {
        const auto i = memo_.find(p);
        if (memo_[i].room == Room::unread) memo_[i] = survey(p);
        return i;
    }

    // Where a body in the cell `from` gets with a step in x and z.
    std::optional<std::uint32_t> step(std::uint32_t from, int dx, int dz) {
        if (dx && dz) {
            // Around a corner only over cells it could also walk through.
            const auto a = level(from, dx, 0), b = level(from, 0, dz);
            if (!a || !b || memo_[*a].door || memo_[*b].door) return {};
            const auto to = level(from, dx, dz);
            return to && !memo_[*to].door ? to : std::nullopt;
        }
        const auto start = memo_[from].at;
        const float floor = memo_[from].floor;
        BlockPos p{start.x + dx, start.y, start.z + dz};
        auto i = look(p);
        if (memo_[i].holds()) return i;
        if (memo_[i].room == Room::climb) {
            ++p.y;
            i = look(p);
            const float rise = 1.f + memo_[i].floor - floor;
            if (!memo_[i].holds() || rise >= 1.5f) return {};
            if (rise > body_.step && !headroom(start)) return {};
            return i;
        }
        if (memo_[i].room != Room::open) return {};
        for (int n = 1; n <= body_.drop; ++n) {
            --p.y;
            i = look(p);
            const auto room = memo_[i].room;
            // Water ends a drop, also for what sinks in it and where nothing
            // is below (nav_drops: they fell through it out of the world).
            if (room == Room::open && memo_[i].wet) return i;
            if (room == Room::open) continue;
            if (!memo_[i].holds()) return {};
            return room == Room::swim && n > body_.water_drop ? std::nullopt : std::optional(i);
        }
        return {};
    }

private:
    std::optional<std::uint32_t> level(std::uint32_t from, int dx, int dz) {
        const auto start = memo_[from].at;
        const auto i = look({start.x + dx, start.y, start.z + dz});
        return memo_[i].holds() ? std::optional(i) : std::nullopt;
    }

    bool headroom(BlockPos p) {
        for (int x = 0; x < body_.wide; ++x)
            for (int z = 0; z < body_.wide; ++z) {
                const auto m = read_({p.x + x, p.y + body_.tall, p.z + z}).inside;
                if (m == PathMatter::solid || m == PathMatter::tall || m == PathMatter::unloaded) return false;
            }
        return true;
    }

    Cell survey(BlockPos p) {
        Cell out{p};
        bool wet = false, floor = false, refused = false, solid = false, stop = false;
        float height = -1.f;
        const auto charge = [&](PathMatter m) {
            const auto cost = body_.in(m);
            if (cost < 0) refused = true;
            else out.cost = std::max<std::int16_t>(out.cost, cost);
        };
        for (int x = 0; x < body_.wide; ++x)
            for (int z = 0; z < body_.wide; ++z) {
                const int px = p.x + x, pz = p.z + z;
                for (int y = 0; y < body_.tall; ++y) {
                    const auto c = read_({px, p.y + y, pz});
                    switch (c.inside) {
                    case PathMatter::clear: break;
                    case PathMatter::unloaded:
                        missing = true;
                        out.room = Room::blocked;
                        return out;
                    case PathMatter::solid:
                        if (y) stop = true;
                        else solid = true;
                        break;
                    case PathMatter::tall: case PathMatter::iron_door: stop = true; break;
                    case PathMatter::wooden_door:
                        if (body_.opens_doors) out.door = true;
                        else stop = true;
                        break;
                    case PathMatter::water:
                        if (!y) wet = true;
                        charge(c.inside);
                        break;
                    default: charge(c.inside);
                    }
                    if (!y && c.top && c.inside != PathMatter::solid && c.inside != PathMatter::honey &&
                        c.inside != PathMatter::powder && c.above != PathMatter::solid) {
                        // Only carpets have a one-sixteenth top in the two
                        // collision tables. They raise a floor but cannot
                        // bridge a gap (nav_shapes gap_1_carpet).
                        if (c.top != 1) floor = true;
                        height = std::max(height, c.top / 16.f);
                    }
                    if (stop) {
                        out.room = Room::blocked;
                        return out;
                    }
                }
                if (solid) continue;
                const auto below = read_({px, p.y - 1, pz});
                if (below.above != PathMatter::clear && below.above != PathMatter::unloaded) {
                    floor = true;
                    height = std::max(height, below.top / 16.f - 1.f);
                    if (below.above == PathMatter::powder) refused |= !body_.treads_powder;
                    else if (below.above != PathMatter::solid) charge(below.above);
                } else if (body_.treads_lava && below.inside == PathMatter::lava) {
                    floor = true;
                    height = std::max(height, -.5f);
                }
            }
        if (solid) {
            out.room = Room::climb;
            return out;
        }
        if (refused) {
            out.room = Room::blocked;
            return out;
        }
        if (wet && (body_.floats || body_.dives)) {
            out.room = Room::swim;
            out.floor = .5f;
            return out;
        }
        if (body_.flies) {
            out.room = Room::swim;
            out.floor = std::max(height, 0.f);
            return out;
        }
        if (!floor) {
            out.wet = wet;
            out.room = Room::open;
            return out;
        }
        out.room = Room::stand;
        out.floor = height;
        // Only a full search prices the neighbors. A foothold or edge
        // still checks the body's own costs for forbidden cells.
        if (costs && !out.cost) out.cost = margin(p);
        return out;
    }

    // What lies around a cell it can stand in, one cell away and one up or down.
    std::int16_t margin(BlockPos p) {
        std::int16_t most = 0;
        for (int x = -1; x <= body_.wide; ++x)
            for (int z = -1; z <= body_.wide; ++z) {
                if (x >= 0 && x < body_.wide && z >= 0 && z < body_.wide) continue;
                for (int y = -1; y <= 1; ++y) {
                    const auto near = read_({p.x + x, p.y + y, p.z + z}).near;
                    if (near != PathMatter::clear) most = std::max<std::int16_t>(most, body_.beside(near));
                }
            }
        return most;
    }

    Source read_;
    const PathBody& body_;
    Memo& memo_;
};

struct Entry {
    double total;
    std::uint32_t order, cell;
    // The least first, and of equal ones the oldest.
    bool operator<(const Entry& o) const noexcept { return total != o.total ? total > o.total : order > o.order; }
};

// Both official servers leave the shortest way for a cheaper one as if they
// weighed the straight distance that is left with this factor (nav_cost).
constexpr double pull = 1.5;

thread_local Memo memo;
thread_local std::vector<Entry> frontier;

template <class Source>
Way search(Source source, const PathBody& body, BlockPos start, BlockPos goal) {
    Survey survey(source, body, memo);
    Way result;
    const auto left = [&](BlockPos p) {
        const double x = goal.x - p.x, y = goal.y - p.y, z = goal.z - p.z;
        return std::sqrt(x * x + y * y + z * z);
    };
    const auto first = survey.look(start);
    if (memo[first].room == Room::blocked && survey.missing) {
        result.end = WayEnd::incomplete;
        return result;
    }
    // It starts where it is, whatever that place is like.
    memo[first].way = 0;
    if (memo[first].room == Room::climb || memo[first].room == Room::blocked) memo[first].floor = 0;
    frontier.clear();
    std::uint32_t order = 0, best = first;
    double nearest = left(start);
    frontier.push_back({nearest * pull, order++, first});
    constexpr std::array<std::pair<int, int>, 8> offsets{{{0, 1}, {-1, 0}, {1, 0}, {0, -1}, {-1, 1}, {1, 1}, {-1, -1}, {1, -1}}};
    const auto reach = [&](std::uint32_t from, std::uint32_t to) {
        const auto a = memo[from].at, b = memo[to].at;
        if (memo[to].closed) return;
        const double x = b.x - a.x, y = b.y - a.y, z = b.z - a.z, d = std::sqrt(x * x + y * y + z * z);
        const double length = memo[from].length + d;
        if (length >= body.travel) return;
        const auto cost = !body.careless ? memo[to].cost : memo[to].cost && !memo[from].cost ? 3 : 0;
        const double way = memo[from].way + d + cost;
        if (memo[to].way >= 0 && memo[to].way <= way) return;
        memo[to].way = way;
        memo[to].length = length;
        memo[to].parent = from;
        const double h = left(b);
        if (h < nearest) {
            nearest = h;
            best = to;
        }
        frontier.push_back({way + h * pull, order++, to});
        std::push_heap(frontier.begin(), frontier.end());
    };
    while (!frontier.empty()) {
        std::pop_heap(frontier.begin(), frontier.end());
        const auto now = frontier.back().cell;
        frontier.pop_back();
        if (memo[now].closed) continue;
        if (left(memo[now].at) == 0) {
            result.end = WayEnd::reached;
            best = now;
            break;
        }
        if (result.expanded == body.budget) {
            result.end = WayEnd::exhausted;
            break;
        }
        ++result.expanded;
        memo[now].closed = true;
        for (const auto& [dx, dz] : offsets)
            if (const auto to = survey.step(now, dx, dz)) reach(now, *to);
        if ((body.dives || body.flies) && memo[now].room == Room::swim)
            for (const int dy : {1, -1}) {
                const auto at = memo[now].at;
                const auto over = survey.look({at.x, at.y + dy, at.z});
                if (!memo[over].holds()) continue;
                reach(now, over);
                // Also slantwise, where both ways around are free (nav_water).
                for (const auto& [dx, dz] : offsets) {
                    if (dx && dz) continue;
                    const auto side = survey.look({at.x + dx, at.y, at.z + dz});
                    if (!memo[side].holds()) continue;
                    const auto to = survey.look({at.x + dx, at.y + dy, at.z + dz});
                    if (memo[to].holds()) reach(now, to);
                }
            }
    }
    if (result.end == WayEnd::blocked && survey.missing) result.end = WayEnd::incomplete;
    for (auto i = best;; i = memo[i].parent) {
        result.cells.push_back(memo[i].at);
        if (i == first) break;
    }
    std::ranges::reverse(result.cells);
    return result;
}
} // namespace

BlockPos path_anchor(contracts::Vec3 feet, std::uint8_t wide) noexcept {
    const double back = (wide - 1) * .5;
    return contracts::block_of({feet.x - back, feet.y, feet.z - back});
}

Way find_way(RuleContext& ctx, const PathBody& body, BlockPos start, BlockPos goal) {
    thread_local RecentPaths<PathBody, PathCell, Way> recent;
    return recent.find(ctx, body, start, goal, WorldCells{ctx},
                       [&](auto read) { return search(read, body, start, goal); });
}

Way find_way(const PathCells& cells, const PathBody& body, BlockPos start, BlockPos goal) {
    return search(TestCells{cells}, body, start, goal);
}

std::optional<BlockPos> way_step(RuleContext& ctx, const PathBody& body, BlockPos start, int dx, int dz) {
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1 || (!dx && !dz)) return {};
    Survey<WorldCells, false> survey(WorldCells{ctx}, body, memo);
    const auto from = survey.look(start);
    if (memo[from].room == Room::climb || memo[from].room == Room::blocked) memo[from].floor = 0;
    const auto to = survey.step(from, dx, dz);
    return to ? std::optional(memo[*to].at) : std::nullopt;
}

std::optional<double> foothold(RuleContext& ctx, const PathBody& body, BlockPos p) {
    Survey<WorldCells, false> survey(WorldCells{ctx}, body, memo);
    const auto i = survey.look(p);
    if (!memo[i].holds()) return {};
    return p.y + static_cast<double>(memo[i].floor);
}

} // namespace circuit::gameplay::detail
