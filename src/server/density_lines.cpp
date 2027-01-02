// SPDX-License-Identifier: AGPL-3.0-only
#include "density_lines.hpp"
#include <bit>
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

// The steps that evaluate a noise along Y know only their overall range.
bool follows_noise(const Step& step) noexcept { return !step.constant_y && step.effort; }

// The steps whose bounds follow from those of other steps, or from the height.
bool composed(const Step& e) noexcept {
    return e.op >= Op::add || e.op == Op::clamp || e.op == Op::choice || e.op == Op::grid || e.op == Op::gradient;
}

double gradient(const Step& e, int y) {
    return y < e.from ? e.low : y > e.to ? e.high : between(e.low, e.high, (y - e.from) / (e.to - e.from));
}

int modulo(int a, int b) noexcept {
    const int rest = a % b;
    return rest < 0 ? rest + b : rest;
}
} // namespace

Line::Line(Field& field, Kind kind, int count, int stride, Line* cells)
    : field_(field), kind_(kind), count_(count), stride_(stride), cells_(cells),
      shift_(cells ? std::countr_zero(static_cast<unsigned>(cells->stride_ / stride)) : 0),
      rows_(field.graph().steps.size()), limits_(rows_.size()) {}

Mask Line::coarse(const Mask& samples) const {
    if (!cells_) return samples;
    Mask result;
    samples.runs([&](int first, int last) { result |= Mask::range(first >> shift_, ((last - 1) >> shift_) + 1); });
    return result;
}

Mask Line::fine(const Mask& samples, const Mask& within) const {
    if (!cells_) return samples;
    Mask result;
    samples.runs([&](int first, int last) { result |= Mask::range(first << shift_, last << shift_); });
    return result &= within;
}

void Line::move(int x, int y, int z) {
    const bool turned = placed_ && x == x_ && z == z_;
    if (turned && y == y_) return;
    const auto& steps = field_.graph().steps;
    for (const int i : used_)
        if (steps[i].op != Op::value && !(turned && steps[i].constant_y)) rows_[i]->done = {};
    for (const int i : limited_) limits_[i]->done = {};
    adopted_ = {};
    x_ = x;
    y_ = y;
    z_ = z;
    placed_ = true;
}

void Line::adopt(Seams::Saved corner) {
    const auto& grids = field_.graph().grids;
    for (std::size_t n = 0; n < grids.size(); ++n) {
        if (!corner->done[n].any()) continue;
        auto*& row = rows_[grids[n]];
        if (!row) {
            row = field_.row(count_);
            used_.push_back(grids[n]);
        }
        row->done = corner->done[n];
        std::copy_n(corner->values.data() + n * static_cast<std::size_t>(count_), count_, row->values);
    }
    adopted_ = std::move(corner);
}

// Nothing if the line has no values beyond those that it adopted.
Seams::Saved Line::publish() const {
    const auto& grids = field_.graph().grids;
    Seams::Corner result{std::vector<Mask>(grids.size()), std::vector<double>(grids.size() * static_cast<std::size_t>(count_))};
    bool more = false;
    for (std::size_t n = 0; n < grids.size(); ++n) {
        const auto* row = rows_[grids[n]];
        if (!row) continue;
        result.done[n] = row->done;
        row->done.runs([&](int first, int last) {
            std::copy(row->values + first, row->values + last, result.values.data() + n * static_cast<std::size_t>(count_) + first);
        });
        more |= adopted_ ? row->done.without(adopted_->done[n]).any() : row->done.any();
    }
    return more ? std::make_shared<const Seams::Corner>(std::move(result)) : nullptr;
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
// unless a < b. Ask only one side where the bounds decide, then the cheaper
// one, and the other where it still can matter.
void Line::extreme(const Step& e, double* out, const Mask& want) {
    const auto& steps = field_.graph().steps;
    const bool minimum = e.op == Op::minimum;
    const auto both = [&](const Mask& samples) {
        const auto* a = need(e.a, samples);
        const auto* b = need(e.b, samples);
        samples.runs([&](int first, int last) {
            if (minimum) for (int i = first; i < last; ++i) out[i] = std::isnan(b[i]) ? b[i] : std::min(a[i], b[i]);
            else for (int i = first; i < last; ++i) out[i] = std::isnan(b[i]) ? b[i] : std::max(a[i], b[i]);
        });
    };
    if (e.gap || !follows_noise(e)) return both(want);
    auto& judge = cells_ ? *cells_ : *this;
    const auto area = coarse(want);
    const auto a = judge.bounds(e.a, area), b = judge.bounds(e.b, area);
    // Whether the values of a side rule out every value of the other one.
    const auto first_wins = [&](double low, double high, int i) { return minimum ? high <= b.low[i] : low >= b.high[i]; };
    const auto second_wins = [&](double low, double high, int i) { return minimum ? high < a.low[i] : low > a.high[i]; };
    const auto one = area.where([&](int i) { return first_wins(a.low[i], a.high[i], i); });
    const auto other = area.without(one).where([&](int i) { return second_wins(b.low[i], b.high[i], i); });
    const auto first = fine(one, want), second = fine(other, want);
    const auto open = want.without(first).without(second);
    const auto take = [&](int step, const Mask& samples) {
        if (!samples.any()) return;
        const auto* value = need(step, samples);
        samples.runs([&](int from, int to) { std::copy(value + from, value + to, out + from); });
    };
    take(e.a, first);
    take(e.b, second);
    if (!open.any()) return;
    const bool front = steps[e.a].effort <= steps[e.b].effort;
    const auto* known = need(front ? e.a : e.b, open);
    const auto rest = open.where([&](int i) {
        out[i] = known[i];
        return !(front ? first_wins(known[i], known[i], i >> shift_) : second_wins(known[i], known[i], i >> shift_));
    });
    if (rest.any()) both(rest);
}

void Line::compute(const Step& e, double* out, const Mask& want) {
    const auto& graph = field_.graph();
    const auto unary = [&](auto f) {
        const auto* a = need(e.a, want);
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) out[i] = f(a[i]);
        });
    };
    const auto binary = [&](auto f) {
        const auto* a = need(e.a, want);
        const auto* b = need(e.b, want);
        want.runs([&](int first, int last) {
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
            for (int i = first; i < last; ++i) out[i] = gradient(e, y_ + i * stride_);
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
            const double scale = rarity(e.op, selector[left.front()]);
            const auto same = left.where([&](int i) { return rarity(e.op, selector[i]) == scale; });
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
            const int segment = place(left.front());
            const auto same = left.where([&](int i) { return place(i) == segment; });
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
    case Op::clamp: {
        auto rest = want;
        if (!e.gap && follows_noise(e)) {
            const auto area = coarse(want);
            const auto a = (cells_ ? *cells_ : *this).bounds(e.a, area);
            rest = fine(area.where([&](int i) { return a.low[i] <= e.high && a.high[i] >= e.low; }), want);
            want.without(rest).runs([&](int first, int last) {
                for (int i = first; i < last; ++i) out[i] = a.low[i >> shift_] > e.high ? e.high : e.low;
            });
            if (!rest.any()) return;
        }
        const auto* a = need(e.a, rest);
        rest.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) out[i] = std::clamp(a[i], e.low, e.high);
        });
        return;
    }
    case Op::choice: {
        Mask inside, rest = want;
        if (const auto& selector = graph.steps[e.a]; !selector.gap && follows_noise(selector)) {
            const auto area = coarse(want);
            const auto a = (cells_ ? *cells_ : *this).bounds(e.a, area);
            const auto within = area.where([&](int i) { return a.low[i] >= e.low && a.high[i] < e.high; });
            const auto either = area.without(within).where([&](int i) { return a.high[i] >= e.low && a.low[i] < e.high; });
            inside = fine(within, want);
            rest = fine(either, want);
        }
        if (rest.any()) {
            const auto* a = need(e.a, rest);
            inside |= rest.where([&](int i) { return a[i] >= e.low && a[i] < e.high; });
        }
        const auto outside = want.without(inside);
        if (inside.any()) copy(need(e.b, inside), inside);
        if (outside.any()) copy(need(e.c, outside), outside);
        return;
    }
    case Op::add: return binary([](double a, double b) { return a + b; });
    case Op::multiply: return binary([](double a, double b) { return a * b; });
    case Op::minimum:
    case Op::maximum: return extreme(e, out, want);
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

Bounds Line::bounds(int i, const Mask& want) {
    const auto& step = field_.graph().steps[i];
    if (kind_ != Kind::cell && !follows_noise(step)) {
        const auto* exact = need(i, want);
        return {exact, exact};
    }
    const auto* exact = rows_[i];
    if (!composed(step) && !(exact && exact->done.any())) return field_.range(i);
    auto*& row = limits_[i];
    if (!row) {
        row = field_.limits_.take(1);
        *row = {{}, {}, field_.samples_.take(count_), field_.samples_.take(count_)};
        limited_.push_back(i);
    }
    if (row->precision != field_.precision_) row->done = {};
    row->precision = field_.precision_;
    auto missing = want.without(row->done);
    row->done |= missing;
    if (exact) {
        // A value is its own bound.
        auto known = missing;
        known &= exact->done;
        known.runs([&](int first, int last) {
            std::copy(exact->values + first, exact->values + last, row->low + first);
            std::copy(exact->values + first, exact->values + last, row->high + first);
        });
        missing = missing.without(known);
    }
    if (missing.any()) limit(step, *row, missing);
    return {row->low, row->high};
}

// Every operation here is monotone, and rounding keeps that: the operation on
// the ends of an interval encloses the operation on any value inside.
void Line::limit(const Step& e, const Limits& out, const Mask& want) {
    double *const low = out.low, *const high = out.high;
    const auto set = [&](auto f) {
        want.runs([&](int first, int last) {
            for (int i = first; i < last; ++i) {
                const auto [l, h] = f(i);
                low[i] = l;
                high[i] = h;
            }
        });
    };
    using Ends = std::pair<double, double>;
    if (e.op == Op::gradient) {
        return set([&](int i) {
            const double a = gradient(e, y_ + i * stride_), b = gradient(e, y_ + (i + 1) * stride_ - 1);
            return Ends{std::min(a, b), std::max(a, b)};
        });
    }
    if (!composed(e)) return set([&](int) { return Ends{e.least, e.most}; });
    if (e.op == Op::grid && kind_ == Kind::cell) return field_.enclose(e.resource, x_, z_, want, low, high);
    const auto a = bounds(e.a, want);
    const auto monotone = [&](auto f) { set([&](int i) { return Ends{f(a.low[i]), f(a.high[i])}; }); };
    const auto magnitude = [&](auto f) {
        set([&](int i) {
            const double l = a.low[i], h = a.high[i];
            return Ends{l > 0. ? f(l) : h < 0. ? f(-h) : 0., f(std::max(-l, h))};
        });
    };
    switch (e.op) {
    case Op::grid: return monotone([](double v) { return v; });
    case Op::clamp: return monotone([&](double v) { return std::clamp(v, e.low, e.high); });
    case Op::cube: return monotone([](double v) { return v * v * v; });
    case Op::half: return monotone([](double v) { return v < 0. ? v * .5 : v; });
    case Op::quarter: return monotone([](double v) { return v < 0. ? v * .25 : v; });
    case Op::abs: return magnitude([](double v) { return v; });
    case Op::square: return magnitude([](double v) { return v * v; });
    case Op::squeeze: {
        // Two terms of opposite direction: leave room for their rounding.
        const auto f = [](double v) {
            const auto x = std::clamp(v, -1., 1.);
            return .5 * x - x * x * x / 24.;
        };
        return set([&](int i) { return Ends{f(a.low[i]) - 1e-12, f(a.high[i]) + 1e-12}; });
    }
    case Op::choice: {
        auto inside = want.where([&](int i) { return a.high[i] >= e.low && a.low[i] < e.high; });
        auto outside = want.where([&](int i) { return a.low[i] < e.low || a.high[i] >= e.high; });
        // The selector is worth its price where it spares a dearer side, or
        // where the side is its minimum or maximum with something else.
        const auto& steps = field_.graph().steps;
        if (kind_ == Kind::point && field_.precision_ >= Precision::selectors &&
            steps[e.b].effort + steps[e.c].effort > steps[e.a].effort) {
            const auto bounded = [&](int side) { return steps[side].a == e.a || steps[side].b == e.a; };
            auto both = inside;
            both &= outside;
            auto known = both;
            if (bounded(e.b)) known |= inside;
            if (bounded(e.c)) known |= outside;
            if (known.any()) {
                const auto* value = need(e.a, known);
                known.each([&](int i) { limits_[e.a]->low[i] = limits_[e.a]->high[i] = value[i]; });
                const auto chosen = both.where([&](int i) { return value[i] >= e.low && value[i] < e.high; });
                inside = inside.without(both.without(chosen));
                outside = outside.without(chosen);
            }
        }
        const auto b = bounds(e.b, inside), c = bounds(e.c, outside);
        inside.without(outside).runs([&](int first, int last) {
            std::copy(b.low + first, b.low + last, low + first);
            std::copy(b.high + first, b.high + last, high + first);
        });
        outside.each([&](int i) {
            const bool both = inside.test(i);
            low[i] = both ? std::min(b.low[i], c.low[i]) : c.low[i];
            high[i] = both ? std::max(b.high[i], c.high[i]) : c.high[i];
        });
        return;
    }
    default: break;
    }
    const auto b = bounds(e.b, want);
    switch (e.op) {
    case Op::add: return set([&](int i) { return Ends{a.low[i] + b.low[i], a.high[i] + b.high[i]}; });
    case Op::multiply:
        return set([&](int i) {
            const double p = a.low[i] * b.low[i], q = a.low[i] * b.high[i], r = a.high[i] * b.low[i], s = a.high[i] * b.high[i];
            return Ends{std::min(std::min(p, q), std::min(r, s)), std::max(std::max(p, q), std::max(r, s))};
        });
    case Op::minimum: return set([&](int i) { return Ends{std::min(a.low[i], b.low[i]), std::min(a.high[i], b.high[i])}; });
    case Op::maximum: return set([&](int i) { return Ends{std::max(a.low[i], b.low[i]), std::max(a.high[i], b.high[i])}; });
    default: throw std::logic_error("density bounds of an unknown operation");
    }
}

Field::Field(const Graph& graph, int extent, int stride)
    : graph_(graph), stride_(stride), tiles_(extent / 4 + 1), corners_(extent / graph.width + 1) {
    ranges_.resize(graph.steps.size());
    tile_lines_.reserve(static_cast<std::size_t>(tiles_ * tiles_));
    for (int i = 0; i < tiles_ * tiles_; ++i) tile_lines_.emplace_back(*this, Line::Kind::tile, 1, 1);
    if (graph.grids.empty() || !extent) return;
    const int across = corners_ * corners_;
    corner_lines_.reserve(static_cast<std::size_t>(across));
    for (int i = 0; i < across; ++i)
        corner_lines_.emplace_back(*this, Line::Kind::point, graph.shape.height / graph.height + 1, graph.height);
    edges_.resize(graph.grids.size() * static_cast<std::size_t>(across));
    faces_.resize(graph.grids.size() * static_cast<std::size_t>(corners_ * graph.width));
    for (int y = 0; y < graph.height; y += stride) rise_.push_back(y / static_cast<double>(graph.height));
}

Bounds Field::range(int step) {
    auto& [low, high] = ranges_[static_cast<std::size_t>(step)];
    if (!low) {
        const int count = graph_.shape.height / graph_.height + 1;
        auto *least = samples_.take(count), *most = samples_.take(count);
        std::fill_n(least, count, graph_.steps[static_cast<std::size_t>(step)].least);
        std::fill_n(most, count, graph_.steps[static_cast<std::size_t>(step)].most);
        low = least;
        high = most;
    }
    return {low, high};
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

Line& Field::corner(int x, int z) {
    auto& line = corner_lines_[static_cast<std::size_t>(modulo(z / graph_.width, corners_) * corners_ + modulo(x / graph_.width, corners_))];
    if (line.place() == contracts::ChunkPos{x, z}) return line;
    line.move(x, graph_.shape.min_y, z);
    if (seams_ && (x % 16 == 0 || z % 16 == 0))
        if (const auto known = seams_->find({x / graph_.width, z / graph_.width})) line.adopt(known);
    return line;
}

void Field::leave_corners() const {
    for (const auto& line : corner_lines_)
        if (const auto at = line.place(); at && (at->x % 16 == 0 || at->z % 16 == 0))
            if (auto values = line.publish()) seams_->keep({at->x / graph_.width, at->z / graph_.width}, std::move(values));
}

void Field::enclose(int grid, int x, int z, const Mask& cells, double* low, double* high) {
    const int step = graph_.grids[static_cast<std::size_t>(grid)];
    Mask ends;
    cells.runs([&](int first, int last) { ends |= Mask::range(first, last + 1); });
    const bool exact = precision_ == Precision::corners;
    bool begun = false;
    for (const int dz : {0, graph_.width}) for (const int dx : {0, graph_.width}) {
        auto& line = corner(x + dx, z + dz);
        if (exact) (void)line.need(step, ends);
        const auto at = line.bounds(step, ends);
        cells.runs([&](int first, int last) { for (int i = first; i < last; ++i) {
            double least = std::min(at.low[i], at.low[i + 1]), most = std::max(at.high[i], at.high[i + 1]);
            // An interpolated value can pass its corners by a rounding.
            least -= std::abs(least) * 1e-12;
            most += std::abs(most) * 1e-12;
            low[i] = begun ? std::min(low[i], least) : least;
            high[i] = begun ? std::max(high[i], most) : most;
        }});
        begun = true;
    }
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
    const auto* samples_at = corner(x, z).need(graph_.grids[static_cast<std::size_t>(grid)], ends);
    const int samples = static_cast<int>(rise_.size());
    missing.runs([&](int first, int last) {
        for (int cell = first; cell < last; ++cell)
            for (int i = 0; i < samples; ++i)
                row.values[cell * samples + i] = between(samples_at[cell], samples_at[cell + 1], rise_[static_cast<std::size_t>(i)]);
    });
    row.done |= missing;
    return row.values;
}

const double* Field::face(int grid, int x, int z, const Mask& cells) {
    const auto at = static_cast<std::size_t>(modulo(z / graph_.width, corners_) * graph_.width + modulo(x, graph_.width));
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
