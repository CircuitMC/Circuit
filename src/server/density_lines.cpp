// SPDX-License-Identifier: AGPL-3.0-only
#include "density_lines.hpp"
#include <cmath>
#include <stdexcept>

namespace circuit::server::density {
namespace {
// One rounding for each operation, in this order, wherever it is used.
double between(double a, double b, double t) {
    return a + t * (b - a);
}

void blend(double* out, const double* a, const double* b, double t, int first, int last) {
    for (int i = first; i < last; ++i) out[i] = between(a[i], b[i], t);
}

// The input selects a scale, including the lower endpoint of
// each band. The noise still varies with Y for a constant selector.
double rarity(Op op, double selector) noexcept {
    if (op == Op::rarity_one) {
        if (selector < -.5) return .75;
        if (selector < 0.) return 1.;
        if (selector < .5) return 1.5;
        return 2.;
    }
    if (selector < -.75) return .5;
    if (selector < -.5) return .75;
    if (selector < .5) return 1.;
    if (selector < .75) return 2.;
    return 3.;
}

int modulo(int a, int b) noexcept {
    const int rest = a % b;
    return rest < 0 ? rest + b : rest;
}
} // namespace

Mask Mask::range(int from, int to) noexcept {
    Mask result;
    for (int word = 0; word < capacity / 64; ++word) {
        const int low = std::clamp(from - word * 64, 0, 64), high = std::clamp(to - word * 64, 0, 64);
        if (low < high) result.words_[word] = (high == 64 ? ~std::uint64_t{} : (std::uint64_t{1} << high) - 1) & (~std::uint64_t{} << low);
    }
    return result;
}

bool Mask::any() const noexcept {
    std::uint64_t all{};
    for (const auto word : words_) all |= word;
    return all;
}

Mask Mask::without(const Mask& other) const noexcept {
    Mask result;
    for (std::size_t i = 0; i < words_.size(); ++i) result.words_[i] = words_[i] & ~other.words_[i];
    return result;
}

Mask& Mask::operator|=(const Mask& other) noexcept {
    for (std::size_t i = 0; i < words_.size(); ++i) words_[i] |= other.words_[i];
    return *this;
}

Line::Line(Field& field, Kind kind, int count, int stride)
    : field_(field), kind_(kind), count_(count), stride_(stride), rows_(field.graph().steps.size()) {}

void Line::move(int x, int y, int z) {
    const bool turned = placed_ && x == x_ && z == z_;
    if (turned && y == y_) return;
    const auto& steps = field_.graph().steps;
    for (const int i : used_)
        if (steps[i].op != Op::value && !(turned && steps[i].constant_y)) rows_[i]->done = {};
    x_ = x;
    y_ = y;
    z_ = z;
    placed_ = true;
}

const double* Line::need(int i, const Mask& want) {
    const auto& step = field_.graph().steps[i];
    auto*& row = rows_[i];
    if (!row) {
        row = field_.row(count_);
        used_.push_back(i);
    }
    auto& [done, values] = *row;
    if (step.constant_y) {
        // One sample answers for the whole line.
        if (done.test(0)) return values;
        compute(step, values, Mask::range(0, 1));
        std::fill(values + 1, values + count_, values[0]);
        done.set(0);
        return values;
    }
    const auto missing = want.without(done);
    if (!missing.any()) return values;
    compute(step, values, missing);
    done |= missing;
    return values;
}

// Hand the heights of all wanted samples to a noise in one piece.
template<class Sample>
void Line::sample(const Mask& want, double* out, Sample&& sample) const {
    std::array<double, Mask::capacity> y, value;
    std::size_t count{};
    want.runs([&](int first, int last) {
        for (int i = first; i < last; ++i) y[count++] = y_ + i * stride_;
    });
    sample(std::span<double>(y.data(), count), value.data());
    count = 0;
    want.runs([&](int first, int last) {
        for (int i = first; i < last; ++i) out[i] = value[count++];
    });
}

// The result of min(a, b) is `a` unless b < a, that of max(a, b) is `a`
// unless a < b. Take the known side where it decides against every value
// of the other one, and leave the rest.
void Line::select(const Step& step, double* out, const Mask& want, const double* value, Mask& rest, bool first) const {
    const auto& other = field_.graph().steps[first ? step.b : step.a];
    want.runs([&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const bool decided = step.op == Op::minimum ? (first ? value[i] <= other.least : value[i] < other.least)
                                                        : (first ? value[i] >= other.most : value[i] > other.most);
            if (decided) out[i] = value[i];
            else rest.set(i);
        }
    });
}

void Line::compute(const Step& e, double* out, const Mask& want) {
    const auto& graph = field_.graph();
    const auto unary = [&](auto f) {
        const auto* a = need(e.a, want);
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) out[i] = f(a[i]);
        });
    };
    const auto binary = [&](const Mask& samples, auto f) {
        const auto* a = need(e.a, samples);
        const auto* b = need(e.b, samples);
        samples.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) out[i] = f(a[i], b[i]);
        });
    };
    const auto copy = [&](const double* from, const Mask& samples) {
        samples.runs([&](int first, int last) { std::copy(from + first, from + last, out + first); });
    };
    const double x = x_, z = z_;
    switch (e.op) {
    case Op::value:
        out[0] = e.low;
        return;
    case Op::gradient:
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) {
                const int y = y_ + i * stride_;
                out[i] = y < e.from ? e.low : y > e.to ? e.high : between(e.low, e.high, (y - e.from) / (e.to - e.from));
            }
        });
        return;
    case Op::islands:
        out[0] = field_.island(x_, z_);
        return;
    case Op::blended:
        sample(want, out, [&](std::span<double> y, double* value) { graph.terrain->line(x_, y, z_, graph.blends[e.resource], value); });
        return;
    case Op::noise:
        sample(want, out, [&](std::span<double> y, double* value) {
            for (auto& v : y) v *= e.high;
            graph.noises[e.resource].line(x * e.low, y, z * e.low, value);
        });
        return;
    case Op::rarity_one:
    case Op::rarity_two: {
        const auto* selector = need(e.a, want);
        for (auto left = want; left.any();) {
            // Few scales exist. Take all samples that share the first one.
            double scale{};
            Mask same;
            left.runs([&](int first, int last) {
                if (scale == 0.) scale = rarity(e.op, selector[first]);
                for (int i = first; i < last; ++i) if (rarity(e.op, selector[i]) == scale) same.set(i);
            });
            sample(same, out, [&](std::span<double> y, double* value) {
                for (auto& v : y) v /= scale;
                graph.noises[e.resource].line(x / scale, y, z / scale, value);
            });
            same.runs([&](int first, int last) {
                for (int i = first; i < last; ++i) out[i] = std::abs(out[i]) * scale;
            });
            left = left.without(same);
        }
        return;
    }
    case Op::shifted: {
        const auto* a = need(e.a, want);
        const auto* b = need(e.b, want);
        const auto* c = need(e.c, want);
        const auto& noise = graph.noises[e.resource];
        if (!e.gap && graph.steps[e.a].constant_y && graph.steps[e.c].constant_y && graph.steps[e.b].constant_y) {
            sample(want, out, [&](std::span<double> y, double* value) {
                for (auto& v : y) v = v * e.high + b[0];
                noise.line(x * e.low + a[0], y, z * e.low + c[0], value);
            });
            return;
        }
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) {
                const int y = y_ + i * stride_;
                // An island gap is never a noise coordinate.
                if (std::isnan(a[i]) || std::isnan(b[i]) || std::isnan(c[i])) out[i] = a[i] + b[i] + c[i];
                else out[i] = noise.sample(x * e.low + a[i], y * e.high + b[i], z * e.low + c[i]);
            }
        });
        return;
    }
    case Op::offset:
        sample(want, out, [&](std::span<double> y, double* value) {
            for (auto& v : y) v *= .25;
            graph.noises[e.resource].line(x * .25, y, z * .25, value);
            for (std::size_t i = 0; i < y.size(); ++i) value[i] = 4. * value[i];
        });
        return;
    case Op::offset_a:
        out[0] = 4. * graph.noises[e.resource].sample(x * .25, 0., z * .25);
        return;
    case Op::offset_b:
        out[0] = 4. * graph.noises[e.resource].sample(z * .25, x * .25, 0.);
        return;
    case Op::flat:
        if (kind_ == Kind::tile) copy(need(e.a, want), want);
        else out[0] = field_.tile(static_cast<int>(&e - graph.steps.data()), x_, z_);
        return;
    case Op::grid:
        // At a corner the interpolation is the identity, even if another
        // grid is nested in it. External points skip it as well.
        if (kind_ == Kind::block) field_.interpolate(e.resource, x_, z_, want, out);
        else copy(need(e.a, want), want);
        return;
    case Op::spline: {
        const auto* coordinate = need(e.a, want);
        const auto& points = graph.curves[e.resource].points;
        const auto place = [&](int i) {
            return std::isnan(coordinate[i]) ? -2 : graph.curves[e.resource].segment(static_cast<float>(coordinate[i]));
        };
        for (auto left = want; left.any();) {
            // Samples between the same two control points read the same ordinates.
            int segment = -3;
            Mask same;
            left.runs([&](int first, int last) {
                if (segment == -3) segment = place(first);
                for (int i = first; i < last; ++i) if (place(i) == segment) same.set(i);
            });
            left = left.without(same);
            if (segment == -2) {
                copy(coordinate, same);
                continue;
            }
            const auto& low = points[static_cast<std::size_t>(std::max(segment, 0))];
            const auto* a = need(low.ordinate, same);
            const bool inside = segment >= 0 && segment + 1 < static_cast<int>(points.size());
            const auto& high = inside ? points[static_cast<std::size_t>(segment) + 1] : low;
            const auto* b = inside ? need(high.ordinate, same) : a;
            same.runs([&](int first, int last) {
                for (int i = first; i < last; ++i) {
                    const auto at = static_cast<float>(coordinate[i]);
                    out[i] = inside ? Curve::between(low, high, static_cast<float>(a[i]), static_cast<float>(b[i]), at)
                                    : Curve::extend(low, static_cast<float>(a[i]), at);
                }
            });
        }
        return;
    }
    case Op::clamp: return unary([&](double v) { return std::clamp(v, e.low, e.high); });
    case Op::choice: {
        const auto* a = need(e.a, want);
        Mask inside;
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) if (a[i] >= e.low && a[i] < e.high) inside.set(i);
        });
        const auto outside = want.without(inside);
        if (inside.any()) copy(need(e.b, inside), inside);
        if (outside.any()) copy(need(e.c, outside), outside);
        return;
    }
    case Op::add: return binary(want, [](double a, double b) { return a + b; });
    case Op::multiply: return binary(want, [](double a, double b) { return a * b; });
    case Op::minimum:
    case Op::maximum: {
        auto rest = want;
        if (const auto &a = graph.steps[e.a], &b = graph.steps[e.b]; !a.gap && !b.gap) {
            const bool first = a.effort <= b.effort;
            rest = {};
            select(e, out, want, need(first ? e.a : e.b, want), rest, first);
            if (!rest.any()) return;
        }
        if (e.op == Op::minimum) binary(rest, [](double a, double b) { return std::isnan(b) ? b : std::min(a, b); });
        else binary(rest, [](double a, double b) { return std::isnan(b) ? b : std::max(a, b); });
        return;
    }
    case Op::abs: return unary([](double v) { return std::abs(v); });
    case Op::square: return unary([](double v) { return v * v; });
    case Op::cube: return unary([](double v) { return v * v * v; });
    case Op::half: return unary([](double v) { return v < 0. ? v * .5 : v; });
    case Op::quarter: return unary([](double v) { return v < 0. ? v * .25 : v; });
    case Op::squeeze:
        return unary([](double v) {
            const auto x = std::clamp(v, -1., 1.);
            return .5 * x - x * x * x / 24.;
        });
    }
    throw std::logic_error("unknown density operation");
}

Field::Field(const Graph& graph, int extent, int stride)
    : graph_(graph), stride_(stride), tiles_(extent / 4 + 1), corners_(extent / graph.width + 1) {
    tile_lines_.reserve(static_cast<std::size_t>(tiles_ * tiles_));
    for (int i = 0; i < tiles_ * tiles_; ++i) tile_lines_.emplace_back(*this, Line::Kind::tile, 1, 1);
    if (graph.grids.empty() || !extent) return;
    const int across = corners_ * corners_;
    corner_lines_.reserve(static_cast<std::size_t>(across));
    for (int i = 0; i < across; ++i)
        corner_lines_.emplace_back(*this, Line::Kind::point, graph.shape.height / graph.height + 1, graph.height);
    edges_.resize(graph.grids.size() * static_cast<std::size_t>(across));
    faces_.resize(graph.grids.size() * static_cast<std::size_t>(corners_));
    for (int y = 0; y < graph.height; y += stride) rise_.push_back(y / static_cast<double>(graph.height));
}

Row* Field::row(int count) {
    auto* row = rows_.take(1);
    row->values = samples_.take(count);
    return row;
}

// A flat cache samples the argument at the lower X and Z edge of every
// global 4x4 tile at Y=0, whatever the width of a noise cell is.
double Field::tile(int step, int x, int z) {
    auto& line = tile_lines_[static_cast<std::size_t>(modulo(z >> 2, tiles_) * tiles_ + modulo(x >> 2, tiles_))];
    line.move(x & ~3, 0, z & ~3);
    return line.need(step, Mask::range(0, 1))[0];
}

double Field::island(int x, int z) {
    return islands_ ? islands_->sample(*graph_.islands, x, z) : graph_.islands->sample(x, z);
}

const double* Field::edge(int grid, int x, int z, const Mask& cells) {
    const auto at = static_cast<std::size_t>(modulo(z / graph_.width, corners_) * corners_ + modulo(x / graph_.width, corners_));
    auto& [west, north, placed, row] = edges_[at * graph_.grids.size() + static_cast<std::size_t>(grid)];
    if (!placed || west != x || north != z) {
        row.done = {};
        west = x;
        north = z;
        placed = true;
    }
    if (!row.values) row.values = samples_.take(graph_.shape.height / stride_);
    const auto missing = cells.without(row.done);
    if (!missing.any()) return row.values;
    Mask ends;
    missing.runs([&](int first, int last) { ends |= Mask::range(first, last + 1); });
    auto& line = corner_lines_[at];
    line.move(x, graph_.shape.min_y, z);
    const auto* corner = line.need(graph_.grids[static_cast<std::size_t>(grid)], ends);
    const int samples = static_cast<int>(rise_.size());
    missing.runs([&](int first, int last) {
        for (int cell = first; cell < last; ++cell)
            for (int i = 0; i < samples; ++i)
                row.values[cell * samples + i] = between(corner[cell], corner[cell + 1], rise_[static_cast<std::size_t>(i)]);
    });
    row.done |= missing;
    return row.values;
}

const double* Field::face(int grid, int x, int z, const Mask& cells) {
    const auto at = static_cast<std::size_t>(modulo(z / graph_.width, corners_));
    auto& [across, north, placed, row] = faces_[at * graph_.grids.size() + static_cast<std::size_t>(grid)];
    if (!placed || across != x || north != z) {
        row.done = {};
        across = x;
        north = z;
        placed = true;
    }
    if (!row.values) row.values = samples_.take(graph_.shape.height / stride_);
    const auto missing = cells.without(row.done);
    if (!missing.any()) return row.values;
    const int inner = modulo(x, graph_.width), west = x - inner;
    const auto* a = edge(grid, west, z, missing);
    const auto* b = edge(grid, west + graph_.width, z, missing);
    const int samples = static_cast<int>(rise_.size());
    missing.runs([&](int first, int last) {
        blend(row.values, a, b, inner / static_cast<double>(graph_.width), first * samples, last * samples);
    });
    row.done |= missing;
    return row.values;
}

// Interpolate along Y, then X, then Z. A block line east or south of the last
// one finds most of the first two already done.
void Field::interpolate(int grid, int x, int z, const Mask& want, double* out) {
    const int samples = static_cast<int>(rise_.size());
    Mask cells;
    want.runs([&](int first, int last) { cells |= Mask::range(first / samples, (last - 1) / samples + 1); });
    const int inner = modulo(z, graph_.width), north = z - inner;
    const auto* a = face(grid, x, north, cells);
    const auto* b = face(grid, x, north + graph_.width, cells);
    want.runs([&](int first, int last) { blend(out, a, b, inner / static_cast<double>(graph_.width), first, last); });
}

} // namespace circuit::server::density
