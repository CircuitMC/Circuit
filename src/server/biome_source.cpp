// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_source.hpp"
#include "climate_order.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include "spatial_density.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/generation_meter.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>

namespace circuit::server {
namespace {
using namespace density_json;
using Field = gameplay::BiomeField;
constexpr std::array<std::string_view, 6> channels{
    "temperature", "vegetation", "continents", "erosion", "depth", "ridges"};

// Neighbouring windows overlap, and each tie belongs to the walk of
// its own column. Reuse the same cached walks as the biome field.
Field::Cells climate_window(const Field& field, contracts::ChunkPos pos, int height) {
    Field::Cells window(height / 4 * 36);
    for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
        const auto cells = field.column({pos.x + dx, pos.z + dz});
        const int x = dx < 0 ? 0 : dx > 0 ? 5 : 1;
        const int z = dz < 0 ? 0 : dz > 0 ? 5 : 1;
        for (int y = 0; y < height / 4; ++y) for (int row = 0; row < (dz ? 1 : 4); ++row) {
            const int from = y * 16 + ((dz < 0 ? 3 : 0) + row) * 4 + (dx < 0 ? 3 : 0);
            std::copy_n(cells.begin() + from, dx ? 1 : 4, window.begin() + y * 36 + (z + row) * 6 + x);
        }
    }
    return window;
}

const SpatialDensity::Definitions& definitions(const data::DataPacks& packs, std::string_view kind) {
    static const SpatialDensity::Definitions empty;
    const auto* values = packs.resources(kind);
    return values ? *values : empty;
}

float endpoint(const Json& t) {
    if (t.kind() != Json::Kind::number || !(t.as_number() >= -2 && t.as_number() <= 2)) unsupported("climate coordinate");
    return static_cast<float>(t.as_number());
}

BiomeSource::Interval range(const Json& a) {
    if (a.kind() == Json::Kind::number) {
        const auto v = endpoint(a);
        return {v, v};
    }
    if (a.kind() != Json::Kind::array || a.items().size() != 2) unsupported("climate interval");
    const auto lo = endpoint(a.items()[0]), hi = endpoint(a.items()[1]);
    if (lo > hi) unsupported("reversed climate interval");
    return {lo, hi};
}

BiomeSource::Parameters climate_parameters(const Json& point) {
    if (point.kind() != Json::Kind::object || point.members().size() != 7) unsupported("climate parameters");
    BiomeSource::Parameters region;
    for (std::size_t i = 0; i < BiomeSource::axes.size(); ++i)
        region.axes[i] = range(field(point, BiomeSource::axes[i]));
    region.offset = static_cast<float>(number(point, "offset", 0, 1));
    return region;
}

struct Checkerboard {
    int shift, height;
    std::vector<std::uint8_t> slots;

    std::optional<Field::Slots> tower(int x, int z) const { return Field::Slots{}.set(cell({x, 0, z})); }

    std::uint8_t cell(contracts::BlockPos p) const {
        const int n = static_cast<int>(slots.size());
        const int square = ((p.x >> 2) >> shift) + ((p.z >> 2) >> shift);
        return slots[(square % n + n) % n];
    }

    Field::Cells operator()(contracts::ChunkPos pos, bool window) const {
        const int margin = window ? 1 : 0;
        const int side = 4 + 2 * margin;
        const std::size_t plane = side * side;
        Field::Cells values(plane * (height / 4));
        const auto n = static_cast<int>(slots.size());
        // Use the signed coordinates of each 4-block cell. Division
        // towards zero would put the negative side in the wrong square.
        for (int z = 0; z < side; ++z) for (int x = 0; x < side; ++x) {
            const int row = (pos.z * 4 + z - margin) >> shift;
            const int col = (pos.x * 4 + x - margin) >> shift;
            values[side * z + x] = slots[((row + col) % n + n) % n];
        }
        for (std::size_t i = plane; i < values.size(); i += plane)
            std::copy_n(values.begin(), plane, values.begin() + static_cast<std::ptrdiff_t>(i));
        return values;
    }
};

Checkerboard checkerboard(BiomeSource source, int height) {
    return {(source.scale + 2) % 32, height, std::move(source.slots)};
}

// Express the squared distance in units of the climate grid. Compute
// distances in double after quantization so very large finite inputs do
// not overflow a signed sum of squares.
double coordinate(float v) {
    const auto scaled = v * 10000.f;
    if (!std::isfinite(scaled)) unsupported("nonfinite climate sample");
    return std::trunc(static_cast<double>(scaled));
}

// The palette order belongs to this source. The five names always come
// from the selected release, independently of any serialized biome IDs.
constexpr std::array end_names{"minecraft:the_end", "minecraft:small_end_islands", "minecraft:end_barrens",
                               "minecraft:end_midlands", "minecraft:end_highlands"};

struct EndBiomes {
    SpatialDensity erosion;
    int bottom, height;

    std::uint8_t cell(contracts::BlockPos p) const {
        const auto c = contracts::chunk_of(p);
        if (std::int64_t{c.x} * c.x + std::int64_t{c.z} * c.z <= 64 * 64) return 0;
        SpatialDensity::Work work;
        return outer(erosion.point(c.x * 16 + 8, p.y, c.z * 16 + 8, work));
    }

    std::optional<Field::Slots> tower(int x, int z) const {
        if (!erosion.constant_y()) return {};
        return Field::Slots{}.set(cell({x, bottom, z}));
    }

    static std::uint8_t outer(double value) {
        if (value > .25) return 4;
        if (value >= -.0625) return 3;
        if (value >= -.21875) return 2;
        return 1;
    }

    Field::Cells operator()(contracts::ChunkPos pos, bool window) const {
        const int margin = window ? 1 : 0;
        const int side = 4 + 2 * margin;
        Field::Cells result((height / 4) * side * side);
        SpatialDensity::Work work;
        const bool fixed = erosion.constant_y();
        // The central disk includes its rim. All 16 cells in a layer
        // share the value at the centre of their own chunk. Border cells
        // therefore sample the neighbouring centre, even before it loads.
        for (int dz = -margin; dz <= margin; ++dz) for (int dx = -margin; dx <= margin; ++dx) {
            const std::int64_t cx = pos.x + dx, cz = pos.z + dz;
            if (cx * cx + cz * cz <= 64 * 64) continue;
            const int x = static_cast<int>(cx * 16 + 8), z = static_cast<int>(cz * 16 + 8);
            const int first_x = dx < 0 ? 0 : dx > 0 ? 5 : margin;
            const int first_z = dz < 0 ? 0 : dz > 0 ? 5 : margin;
            std::uint8_t slot{};
            for (int y = 0; y < height / 4; ++y) {
                if (!y || !fixed) slot = outer(erosion.point(x, bottom + 4 * y, z, work));
                for (int row = first_z; row < first_z + (dz ? 1 : 4); ++row)
                    std::fill_n(result.begin() + (y * side + row) * side + first_x, dx ? 1 : 4, slot);
            }
        }
        return result;
    }
};

struct Region {
    std::array<double, 6> low, high;
    double cost;
    std::uint8_t slot;
};

Region quantized(const BiomeSource::Parameters& p, std::uint8_t slot = 0) {
    Region r{};
    r.slot = slot;
    const auto penalty = coordinate(p.offset);
    r.cost = penalty * penalty;
    for (std::size_t a = 0; a < p.axes.size(); ++a) {
        r.low[a] = coordinate(p.axes[a].lo);
        r.high[a] = coordinate(p.axes[a].hi);
    }
    return r;
}

double cost(const Region& r, const std::array<double, 6>& point, double limit) {
    double value = r.cost;
    for (std::size_t a = 0; a < point.size() && value <= limit; ++a) {
        const double delta = point[a] - std::clamp(point[a], r.low[a], r.high[a]);
        value += delta * delta;
    }
    return value;
}

struct Climate {
    struct Axis {
        double value{};
        std::optional<SpatialDensity> function;
    };
    std::array<Axis, 6> axes;
    std::vector<Region> regions;
    int height;

    gameplay::ClimateTies ties;

    // A branch encloses all parameter intervals below it. The distance
    // to this box plus the least offset penalty is a lower bound, even
    // when the nearest edges belong to different regions.
    struct Branch {
        Region bounds;
        std::size_t first, last;
        std::size_t right{};
    };
    std::vector<Branch> branches;
    std::vector<std::size_t> order;

    void order_report() {
        std::vector<climate::Bounds> boxes(regions.size());
        for (std::size_t i = 0; i < regions.size(); ++i) {
            const auto& r = regions[i];
            for (std::size_t a = 0; a < r.low.size(); ++a) {
                boxes[i].lo[a] = static_cast<int>(r.low[a]);
                boxes[i].hi[a] = static_cast<int>(r.high[a]);
            }
            boxes[i].lo.back() = boxes[i].hi.back() = static_cast<int>(std::sqrt(r.cost));
        }
        std::vector<Region> packed;
        packed.reserve(regions.size());
        for (auto i : climate::report_order(boxes)) packed.push_back(regions[i]);
        regions.swap(packed);
    }

    // The overworld tables hold thousands of regions but only a few depth
    // intervals, and depth is the only channel that follows Y. One search of
    // the other five channels for each interval then answers a whole vertical
    // line of cells. An interval has its own tree, from `root` on.
    struct Interval {
        double low, high;
        std::size_t root;
    };
    std::vector<Interval> intervals;
    static constexpr std::size_t depth_axis = 4;
    static constexpr std::array<std::size_t, 5> level_axes{0, 1, 2, 3, 5};

    void index_depths() {
        std::vector<std::pair<double, double>> spans;
        for (const auto& r : regions) {
            const std::pair span{r.low[depth_axis], r.high[depth_axis]};
            if (std::ranges::find(spans, span) == spans.end()) spans.push_back(span);
            if (spans.size() > 16) return;
        }
        for (const auto& [low, high] : spans) {
            const auto first = order.size();
            for (std::size_t i = 0; i < regions.size(); ++i)
                if (regions[i].low[depth_axis] == low && regions[i].high[depth_axis] == high) order.push_back(i);
            intervals.push_back({low, high, branches.size()});
            build(first, order.size());
        }
    }

    // The best region of every depth interval above one horizontal cell.
    // Costs are sums of squared integers, hence exact in any order.
    struct Line {
        struct Best {
            double cost = std::numeric_limits<double>::infinity();
            std::size_t region{};
            bool tied{};
        };
        std::vector<Best> best;
        std::array<double, 6> level{};
    };
    // The nearest region of one interval, the first one in the order of the
    // table if several are. A region known from a cell nearby narrows the search.
    Line::Best nearest(const Interval& interval, std::array<double, 6> point, std::optional<std::size_t> hint) const {
        point[depth_axis] = interval.low; // No region of the interval is away from it.
        Line::Best best;
        double limit = hint ? cost(regions[*hint], point, best.cost) : best.cost;
        const auto search = [&](auto&& self, std::size_t at) -> void {
            const auto& node = branches[at];
            if (!node.right) {
                for (auto i = node.first; i < node.last; ++i) {
                    const auto region = order[i];
                    const auto d = cost(regions[region], point, limit);
                    if (d > limit) continue;
                    if (d < best.cost) best = {d, region, false};
                    else best = {d, std::min(best.region, region), true};
                    limit = d;
                }
                return;
            }
            auto near = at + 1, far = node.right;
            auto a = cost(branches[near].bounds, point, limit), b = cost(branches[far].bounds, point, limit);
            if (b < a) {
                std::swap(near, far);
                std::swap(a, b);
            }
            if (a <= limit) self(self, near);
            if (b <= limit) self(self, far);
        };
        search(search, interval.root);
        return best;
    }
    // The line may hold another cell, whose winners are then the hints.
    void fill(Line& line, const std::array<double, 6>& point) const {
        line.level = point;
        const bool hints = !line.best.empty();
        line.best.resize(intervals.size());
        for (std::size_t i = 0; i < intervals.size(); ++i)
            line.best[i] = nearest(intervals[i], point, hints ? std::optional(line.best[i].region) : std::nullopt);
    }
    const Region* nearest(const Line& line, double depth, const Region* previous, bool& tied) const {
        double best = std::numeric_limits<double>::infinity();
        std::size_t winner{};
        tied = false;
        for (std::size_t g = 0; g < intervals.size(); ++g) {
            const auto& group = intervals[g];
            const double delta = depth - std::clamp(depth, group.low, group.high);
            const auto& entry = line.best[g];
            const double total = entry.cost + delta * delta;
            if (total > best) continue;
            if (total < best) {
                best = total;
                winner = entry.region;
                tied = entry.tied;
            } else {
                winner = std::min(winner, entry.region);
                tied = true;
            }
        }
        if (tied && previous) {
            auto point = line.level;
            point[depth_axis] = depth;
            if (cost(*previous, point, best) == best) return previous;
        }
        return &regions[winner];
    }

    // Split regions[order[first, last)] until few are left, by the widest axis.
    void build(std::size_t first, std::size_t last) {
        auto box = regions[order[first]];
        auto low = box.low, high = box.high;
        for (std::size_t a = 0; a < low.size(); ++a) low[a] = high[a] = box.low[a] + box.high[a];
        for (auto i = first + 1; i < last; ++i) {
            const auto& r = regions[order[i]];
            box.cost = std::min(box.cost, r.cost);
            for (std::size_t a = 0; a < low.size(); ++a) {
                box.low[a] = std::min(box.low[a], r.low[a]);
                box.high[a] = std::max(box.high[a], r.high[a]);
                const double mid = r.low[a] + r.high[a];
                low[a] = std::min(low[a], mid);
                high[a] = std::max(high[a], mid);
            }
        }
        const auto node = branches.size();
        branches.push_back({box, first, last});
        if (last - first <= 8) return;
        std::size_t axis{};
        for (std::size_t a = 1; a < low.size(); ++a)
            if (high[a] - low[a] > high[axis] - low[axis]) axis = a;
        const auto centre = [&](std::size_t i) { return regions[i].low[axis] + regions[i].high[axis]; };
        const auto split = first + (last - first) / 2;
        std::nth_element(order.begin() + first, order.begin() + split, order.begin() + last,
            [&](auto a, auto b) { return centre(a) != centre(b) ? centre(a) < centre(b) : a < b; });
        build(first, split);
        branches[node].right = branches.size();
        build(split, last);
    }

    // The tree of all regions comes first, then one for each depth interval.
    void index() {
        if (regions.size() <= 16) return;
        order.resize(regions.size());
        std::iota(order.begin(), order.end(), std::size_t{});
        build(0, regions.size());
        index_depths();
    }

    const Region* nearest(const std::array<double, 6>& point, const Region* previous, bool& tied) const {
        double best = std::numeric_limits<double>::infinity();
        const auto distance = [&](const Region& r) { return cost(r, point, best); };
        if (previous) best = distance(*previous);
        const Region* winner = nullptr;
        tied = false;
        const auto consider = [&](const Region& r) {
            const auto d = distance(r);
            if (d > best) return;
            if (!winner || d < best) {
                best = d;
                winner = &r;
                tied = false;
            } else {
                // Keep source priority, or the preceding region on
                // a column tie, independently of the order of traversal.
                tied = true;
                if (&r == previous || (winner != previous && &r < winner)) winner = &r;
            }
        };
        if (branches.empty()) {
            for (const auto& r : regions) consider(r);
            return winner;
        }
        const auto search = [&](auto&& self, std::size_t at) -> void {
            const auto& node = branches[at];
            if (!node.right) {
                for (auto i = node.first; i < node.last; ++i) consider(regions[order[i]]);
                return;
            }
            auto near = at + 1, far = node.right;
            auto a = distance(branches[near].bounds), b = distance(branches[far].bounds);
            if (b < a) {
                std::swap(near, far);
                std::swap(a, b);
            }
            if (a <= best) self(self, near);
            if (b <= best) self(self, far);
        };
        search(search, 0);
        return winner;
    }

    std::optional<std::uint8_t> cell(contracts::BlockPos p) const {
        std::array<double, 6> point;
        SpatialDensity::Work work;
        for (std::size_t i = 0; i < axes.size(); ++i) {
            const auto& axis = axes[i];
            if (axis.function && !axis.function->direct_quart()) return {};
            point[i] = axis.function
                ? coordinate(static_cast<float>(axis.function->point(p.x, p.y, p.z, work))) : axis.value;
        }
        bool tied{};
        const auto* winner = nearest(point, nullptr, tied);
        if (tied && ties == gameplay::ClimateTies::column) return {};
        return winner->slot;
    }

    // Whatever the depth, the winner is the best region of its depth interval.
    std::optional<Field::Slots> tower(int x, int z) const {
        std::array<double, 6> point{};
        SpatialDensity::Work work;
        for (const auto a : level_axes) {
            const auto& axis = axes[a];
            if (axis.function && (!axis.function->direct_quart() || !axis.function->constant_y())) return {};
            point[a] = axis.function ? coordinate(static_cast<float>(axis.function->point(x, 0, z, work))) : axis.value;
        }
        Field::Slots result;
        if (intervals.empty()) {
            // A short list without an index. Keep every region that is the
            // best of its depth interval, with all that tie.
            if (regions.size() > 64) return {};
            const auto level = [&](const Region& r) {
                double sum = r.cost;
                for (const auto a : level_axes) {
                    const double delta = std::max(0., std::max(r.low[a] - point[a], point[a] - r.high[a]));
                    sum += delta * delta;
                }
                return sum;
            };
            for (const auto& r : regions)
                if (std::ranges::none_of(regions, [&](const Region& other) {
                        return other.low[depth_axis] == r.low[depth_axis] && other.high[depth_axis] == r.high[depth_axis] &&
                               level(other) < level(r);
                    })) result.set(r.slot);
            return result;
        }
        Line line;
        fill(line, point);
        for (const auto& entry : line.best) {
            if (entry.tied) return {};
            result.set(regions[entry.region].slot);
        }
        return result;
    }

    Field::Cells operator()(contracts::ChunkPos pos, bool window) const {
        const gameplay::GenerationMeter::Scope scope(window ? "biome window" : "biome column", this, pos);
        std::array<std::vector<double>, 6> fields;
        for (std::size_t a = 0; a < axes.size(); ++a)
            if (const auto& axis = axes[a].function)
                fields[a] = window ? axis->quart_window(pos) : axis->quart_column(pos);
        const int side = window ? 6 : 4, margin = window ? 1 : 0;
        const auto parameters = [&](int i) {
            std::array<double, 6> point;
            for (std::size_t a = 0; a < axes.size(); ++a)
                point[a] = axes[a].function ? coordinate(static_cast<float>(fields[a][i])) : axes[a].value;
            return point;
        };
        const auto level = [&] {
            if (intervals.empty()) return false;
            for (const auto a : level_axes) {
                const auto& f = fields[a];
                for (std::size_t i = side * side; i < f.size(); ++i)
                    if (f[i] != f[i - side * side]) return false;
            }
            return true;
        }();
        std::vector<Line> lines(level ? side * side : 0);
        const Line* last{};
        const auto sample = [&](int i, const Region* previous, bool& tied) {
            if (!level) return nearest(parameters(i), previous, tied);
            auto& line = lines[i % (side * side)];
            const auto point = parameters(i);
            if (line.best.empty()) {
                if (last) line.best = last->best;
                fill(line, point);
                last = &line;
            }
            return nearest(line, point[depth_axis], previous, tied);
        };
        Field::Cells result(height / 4 * side * side);
        bool tied;
        if (ties == gameplay::ClimateTies::declaration) {
            for (std::size_t i = 0; i < result.size(); ++i) result[i] = sample(i, nullptr, tied)->slot;
            return result;
        }

        // Walk each section in X, Y, Z order. Start every column from
        // the same state, even when the first sample is equidistant.
        const Region* previous = nullptr;
        for (int base = 0; base < height / 4; base += 4)
            for (int x = margin; x < margin + 4; ++x)
                for (int y = base; y < base + 4; ++y)
                    for (int z = margin; z < margin + 4; ++z) {
                        const int i = (y * side + z) * side + x;
                        previous = sample(i, previous, tied);
                        result[i] = previous->slot;
                    }
        if (!window) return result;

        // A border cell belongs to a different column. Unique minima are
        // local, but a tie needs the history of its own column. Evaluate
        // each such neighbour at most once and only when necessary.
        std::array<Field::Cells, 9> neighbours;
        constexpr int edge = contracts::world_border / 16;
        for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
            const int dx = (x == 5) - (x == 0), dz = (z == 5) - (z == 0);
            if (!dx && !dz) continue;
            const contracts::ChunkPos owner{pos.x + dx, pos.z + dz};
            auto& column = neighbours[(dz + 1) * 3 + dx + 1];
            for (int y = 0; y < height / 4; ++y) {
                const int i = (y * 6 + z) * 6 + x;
                result[i] = sample(i, nullptr, tied)->slot;
                if (!tied || owner.x < -edge || owner.x >= edge || owner.z < -edge || owner.z >= edge) continue;
                if (column.empty()) column = (*this)(owner, false);
                result[i] = column[y * 16 + (z + 3) % 4 * 4 + (x + 3) % 4];
            }
        }
        return result;
    }
};
// Search in block space. Climate is sampled on the four-block lattice at
// sea-independent Y=0 with the depth channel fixed at zero. A strict
// improvement is required so ties retain the earlier candidate.
contracts::ChunkPos spawn_chunk(const Climate& climate, const std::vector<Region>& targets) {
    SpatialDensity::Work work;
    const auto score = [&](int x, int z) {
        std::array<double, 6> point{};
        for (std::size_t i = 0; i < point.size(); ++i) {
            if (channels[i] == "depth") continue;
            const auto& axis = climate.axes[i];
            point[i] = axis.function
                ? coordinate(static_cast<float>(axis.function->point(x & ~3, 0, z & ~3, work))) : axis.value;
        }
        double distance = std::numeric_limits<double>::infinity();
        for (const auto& t : targets) distance = std::min(distance, cost(t, point, distance));
        return std::pair{distance, x * x + z * z};
    };
    contracts::BlockPos best{};
    auto rank = score(0, 0);
    if (rank.first == 0.) return {};
    // A broad survey selects the centre of the finer search. Each ring
    // uses a nearly constant arc length and starts on the positive Z axis.
    const auto rings = [&](int count, int step) {
        const auto origin = best;
        for (int ring = 1; ring <= count; ++ring) {
            const int radius = step * ring;
            for (float angle = 0.f; angle <= 2.f * std::numbers::pi_v<float>; angle += 1.f / ring) {
                const int x = origin.x + static_cast<int>(std::sin(angle) * radius);
                const int z = origin.z + static_cast<int>(std::cos(angle) * radius);
                if (const auto current = score(x, z); current < rank) {
                    best = {x, 0, z};
                    rank = current;
                }
            }
        }
    };
    rings(4, 512);
    rings(16, 32);
    return contracts::chunk_of(best);
}
} // namespace

std::expected<BiomeSource, std::string> BiomeSource::parse(
    const contracts::VersionBundle& bundle, const auth::Json& source, const data::DataPacks* packs) {
    try {
        BiomeSource result;
        const auto* registries = synced_registries(bundle.schema.registries);
        if (!registries || source.kind() != Json::Kind::object) unsupported("biome source");
        const auto add = [&](const std::string& name) {
            const auto found = std::ranges::find(result.names, name);
            if (found != result.names.end()) {
                result.slots.push_back(static_cast<std::uint8_t>(found - result.names.begin()));
                return;
            }
            if (result.names.size() == 256 || !name.starts_with("minecraft:") ||
                !registry_index(*registries, "minecraft:worldgen/biome", name)) unsupported("unknown biome");
            result.slots.push_back(static_cast<std::uint8_t>(result.names.size()));
            result.names.push_back(name);
        };
        const auto& type = text(source, "type");
        if (type == "minecraft:fixed") {
            if (source.members().size() != 2) unsupported("fixed biome source");
            add(text(source, "biome"));
            return result;
        }
        if (type == "minecraft:the_end") {
            if (source.members().size() != 1) unsupported("end biome source");
            result.kind = Kind::end;
            for (auto name : end_names) add(name);
            return result;
        }
        std::optional<Json> report;
        if (type == "minecraft:multi_noise" && source.find("preset")) {
            if (source.members().size() != 2) unsupported("multi-noise fields");
            result.preset = text(source, "preset");
            const auto* bytes = packs ? packs->biome_parameters(bundle, result.preset) : nullptr;
            if (!bytes) unsupported("multi-noise preset requires the matching biome reports");
            auto decoded = Json::parse(*bytes);
            if (!decoded || decoded->kind() != Json::Kind::object || decoded->members().size() != 1)
                unsupported("biome report");
            report.emplace(std::move(*decoded));
        }
        const auto& list = field(report ? *report : source, "biomes");
        if (list.kind() != Json::Kind::array || list.items().empty() || list.items().size() > (report ? 8192u : 512u))
            unsupported("biome list");
        if (type == "minecraft:checkerboard") {
            result.kind = Kind::checkerboard;
            if (source.members().size() == 3) result.scale = integer(source, "scale", 0, 62);
            else if (source.members().size() != 2) unsupported("checkerboard fields");
            for (const auto& item : list.items()) {
                if (item.kind() != Json::Kind::string) unsupported("checkerboard entry");
                add(item.as_string());
            }
        } else if (type == "minecraft:multi_noise") {
            if (source.members().size() != 2) unsupported("multi-noise fields");
            result.kind = Kind::climate;
            for (const auto& item : list.items()) {
                if (item.kind() != Json::Kind::object || item.members().size() != 2) unsupported("climate entry");
                add(text(item, "biome"));
                result.parameters.push_back(climate_parameters(field(item, "parameters")));
            }
        } else unsupported("biome source type");
        return result;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

std::expected<BiomeMap, std::string> compile_biomes(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, const auth::Json& source,
    const auth::Json& router, std::uint64_t seed, int cell_width, int cell_height,
    gameplay::ClimateTies ties, NoiseRandom mode, bool builtin_settings, const Json* spawn_targets) {
    try {
        auto profile = BiomeSource::parse(bundle, source, &packs);
        if (!profile) return std::unexpected(profile.error());
        std::vector<Region> targets;
        std::optional<contracts::ChunkPos> origin;
        if (spawn_targets) {
            if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
                spawn_targets->kind() != Json::Kind::array || spawn_targets->items().size() > 512)
                unsupported("spawn_target list");
            for (const auto& point : spawn_targets->items()) targets.push_back(quantized(climate_parameters(point)));
            origin.emplace();
        }
        const auto make_map = [&](auto sample) -> std::expected<BiomeMap, std::string> {
            struct Shared {
                decltype(sample) source;
                TileCache<Field::Cells, 64> columns, windows;
            };
            const auto shared = std::make_shared<const Shared>(std::move(sample));
            auto field = Field::create(bundle, seed, profile->names,
                [shared](contracts::ChunkPos pos) {
                    return shared->columns.get(pos, [&] { return shared->source(pos, false); });
                },
                profile->kind == BiomeSource::Kind::climate ? ties : gameplay::ClimateTies::declaration,
                [shared](contracts::BlockPos p) { return shared->source.cell(p); },
                [shared](int x, int z) { return shared->source.tower(x, z); });
            if (!field) return std::unexpected(field.error());
            return BiomeMap{*field, [shared, owners = *field, height = bundle.world.height](contracts::ChunkPos pos) {
                constexpr auto edge = contracts::world_border / 16;
                if (pos.x < -edge || pos.x >= edge || pos.z < -edge || pos.z >= edge)
                    throw std::out_of_range("biome window outside the overworld border");
                return shared->windows.get(pos, [&] {
                    // At the border only the sampler may look beyond the last column.
                    if (owners->climate_ties() == gameplay::ClimateTies::column &&
                        pos.x > -edge && pos.x < edge - 1 && pos.z > -edge && pos.z < edge - 1)
                        return climate_window(*owners, pos, height);
                    return shared->source(pos, true);
                });
            }, origin};
        };
        if (profile->kind == BiomeSource::Kind::end) {
            if (!targets.empty()) unsupported("End biome source with spawn targets");
            for (const auto key : channels) if (key != "erosion") integer(router, key, 0, 0);
            auto erosion = SpatialDensity::compile(field(router, "erosion"), definitions(packs, "worldgen/density_function"),
                                                   definitions(packs, "worldgen/noise"), std::bit_cast<std::int64_t>(seed),
                                                   bundle.world, cell_width, cell_height, mode);
            if (!erosion) return std::unexpected(erosion.error());
            return make_map(EndBiomes{std::move(*erosion), bundle.world.min_y, bundle.world.height});
        }
        if (profile->kind != BiomeSource::Kind::climate && targets.empty()) {
            // A fixed biome can share a verified settings file with a
            // climate source. The fixed reader never samples these fields.
            if (!builtin_settings)
                for (const auto key : channels) integer(router, key, 0, 0);
            return make_map(checkerboard(*profile, bundle.world.height));
        }
        Climate sampler{};
        sampler.ties = ties;
        sampler.height = bundle.world.height;
        for (std::size_t i = 0; i < profile->parameters.size(); ++i)
            sampler.regions.push_back(quantized(profile->parameters[i], profile->slots[i]));
        // The two legacy climate streams belong to the noise settings.
        // Custom biome intervals use the same fields as a named table.
        if (builtin_settings && mode == NoiseRandom::legacy)
            mode = NoiseRandom::nether_climate;
        const auto& functions = definitions(packs, "worldgen/density_function");
        const auto& noises = definitions(packs, "worldgen/noise");
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const auto& expr = field(router, channels[i]);
            auto graph = SpatialDensity::compile(expr, functions, noises, std::bit_cast<std::int64_t>(seed),
                                                  bundle.world, cell_width, cell_height, mode);
            if (!graph) return std::unexpected(graph.error());
            if (expr.kind() == Json::Kind::number)
                sampler.axes[i].value = coordinate(static_cast<float>(expr.as_number()));
            else sampler.axes[i].function.emplace(std::move(*graph));
        }
        if (!targets.empty()) origin = spawn_chunk(sampler, targets);
        if (profile->kind != BiomeSource::Kind::climate)
            return make_map(checkerboard(*profile, bundle.world.height));
        if (!profile->preset.empty() && ties == gameplay::ClimateTies::column) sampler.order_report();
        sampler.index();
        return make_map(std::move(sampler));
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

} // namespace circuit::server
