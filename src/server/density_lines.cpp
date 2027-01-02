// SPDX-License-Identifier: AGPL-3.0-only
#include "density_lines.hpp"
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace circuit::server::density {
namespace {
// One rounding for each operation, in this order, wherever it is used.
double between(double a, double b, double t) {
    return a + t * (b - a);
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

// An interpolated value can pass its corners by a rounding.
std::pair<double, double> loosened(double least, double most) noexcept {
    return {least - std::abs(least) * 1e-12, most + std::abs(most) * 1e-12};
}

int modulo(int a, int b) noexcept {
    const int rest = a % b;
    return rest < 0 ? rest + b : rest;
}
} // namespace

Line::Line(Field& field, Kind kind, int count, int stride, Line* cells)
    : field_(field), kind_(kind), count_(count), stride_(stride), judge_(cells ? cells : this) {
    if (kind == Kind::box) {
        side_ = static_cast<int>(field.across_.size());
        rise_ = static_cast<int>(field.rise_.size());
        unit_ = side_ * side_ * rise_;
    }
}

template<class F>
void Line::each(const Mask& want, F&& f) const {
    want.runs([&](int first, int last) {
        if constexpr (std::is_invocable_v<F, int>) {
            for (int i = first * unit_; i < last * unit_; ++i) f(i);
        } else {
            for (int entry = first; entry < last; ++entry)
                for (int i = entry * unit_; i < (entry + 1) * unit_; ++i) f(i, entry);
        }
    });
}

template<class F>
Mask Line::any(const Mask& want, F&& f) const {
    return want.where([&](int entry) {
        for (int i = entry * unit_; i < (entry + 1) * unit_; ++i) if (f(i, entry)) return true;
        return false;
    });
}

void Line::copy(const double* from, double* out, const Mask& want) const {
    want.runs([&](int first, int last) { std::copy(from + first * unit_, from + last * unit_, out + first * unit_); });
}

// Call f(x, z, heights, samples, values) for each X and Z of a box. What does
// not depend on the height has one sample there, which answers for the entry.
// A box line has a sample for each block of the highest world.
template<class F>
void Line::leaf(const Step& e, const Mask& want, double* out, F&& f) const {
    std::array<double, LevelMask::capacity> y, value;
    std::array<int, LevelMask::capacity> at;
    const int layer = side_ * side_, rises = e.constant_y ? 1 : rise_;
    const int apart = side_ > 1 ? field_.graph().width / side_ : 1;
    std::size_t count{};
    want.each([&](int entry) {
        for (int k = 0; k < rises; ++k) {
            y[count] = y_ + entry * stride_ + (rise_ > 1 ? k * (stride_ / rise_) : 0);
            at[count++] = entry * unit_ + k * layer;
        }
    });
    for (int column = 0; column < layer; ++column) {
        auto heights = y;
        f(x_ + column % side_ * apart, z_ + column / side_ * apart, std::span<double>(heights.data(), count),
          std::span<const int>(at.data(), count), value.data());
        for (std::size_t i = 0; i < count; ++i) out[at[i]] = value[i];
        if (rises < rise_)
            for (std::size_t i = 0; i < count; ++i) for (int k = 1; k < rise_; ++k) out[at[i] + k * layer] = value[i];
        for (auto& i : std::span(at.data(), count)) ++i;
    }
}

void Line::move(int x, int y, int z) {
    const bool turned = placed_ && x == x_ && z == z_;
    if (turned && y == y_) return;
    const auto& steps = field_.graph().steps;
    if (!rows_) {
        const int size = static_cast<int>(steps.size());
        std::fill_n(rows_ = field_.row_tables_.take(size), size, nullptr);
        used_ = field_.lists_.take(size);
    }
    for (const int i : std::span(used_, static_cast<std::size_t>(uses_)))
        if (steps[i].op != Op::value && !(turned && steps[i].constant_y)) rows_[i]->done = {};
    for (const int i : std::span(limited_, static_cast<std::size_t>(limitations_))) limits_[i]->done = {};
    adopted_ = {};
    x_ = x;
    y_ = y;
    z_ = z;
    placed_ = true;
    if (kind_ == Kind::box) above_ = (y - judge_->y_) / stride_;
}

Bounds Line::judged(int step, const Mask& want) {
    if (!above_) return judge_->bounds(step, want);
    Mask there;
    want.runs([&](int first, int last) { there |= Mask::range(first + above_, last + above_); });
    const auto at = judge_->bounds(step, there);
    return {at.low + above_, at.high + above_};
}

void Line::adopt(Seams::Saved corner) {
    const auto& grids = field_.graph().grids;
    for (std::size_t n = 0; n < grids.size(); ++n) {
        if (!corner->done[n].any()) continue;
        auto*& row = rows_[grids[n]];
        if (!row) {
            row = field_.row(count_);
            used_[uses_++] = grids[n];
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
        row = field_.row(count_ * unit_);
        used_[uses_++] = i;
    }
    auto& [done, values] = *row;
    auto missing = want.without(done);
    if (!missing.any()) return values;
    done |= missing;
    if (step.constant_y && kind_ == Kind::corner) {
        const double value = field_.foot(x_, z_).need(i, Mask::range(0, 1))[0];
        missing.runs([&](int first, int last) { std::fill(values + first, values + last, value); });
        return values;
    }
    if (step.constant_y) {
        // One entry answers for the whole line.
        auto known = done.without(missing);
        const int from = known.any() ? known.front() : missing.front();
        if (!known.any()) {
            const auto one = Mask::range(from, from + 1);
            compute(step, values, one);
            missing = missing.without(one);
        }
        missing.each([&](int entry) { std::copy_n(values + from * unit_, unit_, values + entry * unit_); });
        return values;
    }
    compute(step, values, missing);
    return values;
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
        if (minimum) each(samples, [&](int i) { out[i] = std::isnan(b[i]) ? b[i] : std::min(a[i], b[i]); });
        else each(samples, [&](int i) { out[i] = std::isnan(b[i]) ? b[i] : std::max(a[i], b[i]); });
    };
    if (e.gap || !follows_noise(e)) return both(want);
    const auto a = judged(e.a, want), b = judged(e.b, want);
    // Whether the values of a side rule out every value of the other one.
    const auto first_wins = [&](double low, double high, int i) { return minimum ? high <= b.low[i] : low >= b.high[i]; };
    const auto second_wins = [&](double low, double high, int i) { return minimum ? high < a.low[i] : low > a.high[i]; };
    const auto first = want.where([&](int i) { return first_wins(a.low[i], a.high[i], i); });
    const auto second = want.without(first).where([&](int i) { return second_wins(b.low[i], b.high[i], i); });
    const auto open = want.without(first).without(second);
    if (first.any()) copy(need(e.a, first), out, first);
    if (second.any()) copy(need(e.b, second), out, second);
    if (!open.any()) return;
    const bool front = steps[e.a].effort <= steps[e.b].effort;
    const auto* known = need(front ? e.a : e.b, open);
    const auto rest = any(open, [&](int i, int entry) {
        return !(front ? first_wins(known[i], known[i], entry) : second_wins(known[i], known[i], entry));
    });
    copy(known, out, open.without(rest));
    if (rest.any()) both(rest);
}

void Line::choose(const Step& e, double* out, const Mask& want) {
    const auto& selector = field_.graph().steps[e.a];
    const auto within = [&](double v) { return v >= e.low && v < e.high; };
    Mask inside, mixed = want;
    if (!selector.gap && follows_noise(selector)) {
        const auto a = judged(e.a, want);
        inside = want.where([&](int i) { return a.low[i] >= e.low && a.high[i] < e.high; });
        mixed = want.without(inside).where([&](int i) { return a.high[i] >= e.low && a.low[i] < e.high; });
    }
    auto outside = want.without(inside).without(mixed);
    const double* a{};
    if (mixed.any()) {
        a = need(e.a, mixed);
        const auto some = any(mixed, [&](int i, int) { return within(a[i]); });
        const auto others = any(mixed, [&](int i, int) { return !within(a[i]); });
        inside |= some.without(others);
        outside |= others.without(some);
        mixed = some.without(some.without(others));
    }
    auto wanted = inside;
    wanted |= mixed;
    if (wanted.any()) copy(need(e.b, wanted), out, wanted);
    wanted = outside;
    wanted |= mixed;
    if (!wanted.any()) return;
    const auto* c = need(e.c, wanted);
    copy(c, out, outside);
    each(mixed, [&](int i) { if (!within(a[i])) out[i] = c[i]; });
}

void Line::bend(const Step& e, double* out, const Mask& want) {
    const auto& curve = field_.graph().curves[e.resource];
    const auto& points = curve.points;
    const auto* coordinate = need(e.a, want);
    const auto place = [&](int i) { return std::isnan(coordinate[i]) ? -2 : curve.segment(static_cast<float>(coordinate[i])); };
    // Samples between the same two control points read the same ordinates.
    std::array<bool, 4> few{};
    std::span<bool> met(few);
    std::unique_ptr<bool[]> flags;
    if (points.size() + 2 > met.size()) {
        flags = std::make_unique<bool[]>(points.size() + 2);
        met = {flags.get(), points.size() + 2};
    }
    each(want, [&](int i) { met[static_cast<std::size_t>(place(i) + 2)] = true; });
    for (int segment = -2; segment < static_cast<int>(points.size()); ++segment) {
        if (!met[static_cast<std::size_t>(segment + 2)]) continue;
        const auto same = any(want, [&](int i, int) { return place(i) == segment; });
        if (segment == -2) {
            each(same, [&](int i) { if (place(i) == segment) out[i] = coordinate[i]; });
            continue;
        }
        const auto& low = points[static_cast<std::size_t>(std::max(segment, 0))];
        const auto* a = need(low.ordinate, same);
        const bool inside = segment >= 0 && segment + 1 < static_cast<int>(points.size());
        const auto& high = inside ? points[static_cast<std::size_t>(segment) + 1] : low;
        const auto* b = inside ? need(high.ordinate, same) : a;
        each(same, [&](int i) {
            if (place(i) != segment) return;
            const auto at = static_cast<float>(coordinate[i]);
            out[i] = inside ? Curve::between(low, high, static_cast<float>(a[i]), static_cast<float>(b[i]), at)
                            : Curve::extend(low, static_cast<float>(a[i]), at);
        });
    }
}

void Line::compute(const Step& e, double* out, const Mask& want) {
    const auto& graph = field_.graph();
    const auto unary = [&](auto f) {
        const auto* a = need(e.a, want);
        each(want, [&](int i) { out[i] = f(a[i]); });
    };
    const auto binary = [&](auto f) {
        const auto* a = need(e.a, want);
        const auto* b = need(e.b, want);
        each(want, [&](int i) { out[i] = f(a[i], b[i]); });
    };
    using Heights = std::span<double>;
    using Samples = std::span<const int>;
    const auto& noise = [&]() -> const TerrainNoise& { return graph.noises[e.resource]; };
    switch (e.op) {
    case Op::value: return each(want, [&](int i) { out[i] = e.low; });
    case Op::gradient:
        want.each([&](int entry) {
            const int layer = side_ * side_, apart = stride_ / rise_;
            for (int k = 0; k < rise_; ++k) std::fill_n(out + entry * unit_ + k * layer, layer, gradient(e, y_ + entry * stride_ + k * apart));
        });
        return;
    case Op::islands:
        return leaf(e, want, out, [&](int x, int z, Heights, Samples, double* value) { value[0] = field_.island(x, z); });
    case Op::blended:
        return leaf(e, want, out, [&](int x, int z, Heights y, Samples, double* value) {
            graph.terrain->line(x, y, z, graph.blends[e.resource], value);
        });
    case Op::noise:
        return leaf(e, want, out, [&](double x, double z, Heights y, Samples, double* value) {
            for (auto& v : y) v *= e.high;
            noise().line(x * e.low, y, z * e.low, value);
        });
    case Op::rarity_one:
    case Op::rarity_two: {
        const auto* selector = need(e.a, want);
        return leaf(e, want, out, [&](double x, double z, Heights y, Samples at, double* value) {
            // Few scales exist. Take all samples that share one.
            std::array<double, LevelMask::capacity> part, result;
            std::array<bool, LevelMask::capacity> taken{};
            for (std::size_t first = 0; first < y.size(); ++first) {
                if (taken[first]) continue;
                const double scale = rarity(e.op, selector[at[first]]);
                const auto same = [&](std::size_t i) { return rarity(e.op, selector[at[i]]) == scale; };
                std::size_t count{};
                for (std::size_t i = first; i < y.size(); ++i) if (same(i)) part[count++] = y[i] / scale;
                noise().line(x / scale, {part.data(), count}, z / scale, result.data());
                count = 0;
                for (std::size_t i = first; i < y.size(); ++i) {
                    if (!same(i)) continue;
                    value[i] = std::abs(result[count++]) * scale;
                    taken[i] = true;
                }
            }
        });
    }
    case Op::shifted: {
        const auto* a = need(e.a, want);
        const auto* b = need(e.b, want);
        const auto* c = need(e.c, want);
        const bool straight = !e.gap && graph.steps[e.a].constant_y && graph.steps[e.b].constant_y && graph.steps[e.c].constant_y;
        return leaf(e, want, out, [&](double x, double z, Heights y, Samples at, double* value) {
            if (straight) {
                for (auto& v : y) v = v * e.high + b[at[0]];
                noise().line(x * e.low + a[at[0]], y, z * e.low + c[at[0]], value);
                return;
            }
            for (std::size_t k = 0; k < y.size(); ++k) {
                const int i = at[k];
                // An island gap is never a noise coordinate.
                if (std::isnan(a[i]) || std::isnan(b[i]) || std::isnan(c[i])) value[k] = a[i] + b[i] + c[i];
                else value[k] = noise().sample(x * e.low + a[i], y[k] * e.high + b[i], z * e.low + c[i]);
            }
        });
    }
    case Op::offset:
        return leaf(e, want, out, [&](double x, double z, Heights y, Samples, double* value) {
            for (auto& v : y) v *= .25;
            noise().line(x * .25, y, z * .25, value);
            for (std::size_t i = 0; i < y.size(); ++i) value[i] = 4. * value[i];
        });
    case Op::offset_a:
        return leaf(e, want, out, [&](double x, double z, Heights, Samples, double* value) {
            value[0] = 4. * noise().sample(x * .25, 0., z * .25);
        });
    case Op::offset_b:
        return leaf(e, want, out, [&](double x, double z, Heights, Samples, double* value) {
            value[0] = 4. * noise().sample(z * .25, x * .25, 0.);
        });
    case Op::flat:
        if (kind_ == Kind::tile) return copy(need(e.a, want), out, want);
        return leaf(e, want, out, [&](int x, int z, Heights, Samples, double* value) {
            value[0] = field_.tile(static_cast<int>(&e - graph.steps.data()), x, z);
        });
    case Op::grid:
        // At a corner the interpolation is the identity, even if another
        // grid is nested in it. External points skip it as well.
        if (kind_ == Kind::box) field_.interpolate(e.resource, x_, z_, want, above_, out);
        else copy(need(e.a, want), out, want);
        return;
    case Op::spline: return bend(e, out, want);
    case Op::clamp: {
        auto rest = want;
        if (!e.gap && follows_noise(e)) {
            const auto a = judged(e.a, want);
            rest = want.where([&](int i) { return a.low[i] <= e.high && a.high[i] >= e.low; });
            each(want.without(rest), [&](int i, int entry) { out[i] = a.low[entry] > e.high ? e.high : e.low; });
            if (!rest.any()) return;
        }
        const auto* a = need(e.a, rest);
        return each(rest, [&](int i) { out[i] = std::clamp(a[i], e.low, e.high); });
    }
    case Op::choice: return choose(e, out, want);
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
    const bool loose = kind_ == Kind::cell || kind_ == Kind::layer || kind_ == Kind::hull;
    const bool level = kind_ == Kind::hull && step.constant_y;
    if (!loose && !follows_noise(step)) {
        const auto* exact = need(i, want);
        return {exact, exact};
    }
    const auto* exact = rows_[i];
    const bool estimated = step.op == Op::blended && kind_ == Kind::corner;
    if (exact && !want.without(exact->done).any()) return {exact->values, exact->values};
    if (!composed(step) && !estimated && !level && !(exact && exact->done.any())) return field_.range(i);
    if (!limits_) {
        const int size = static_cast<int>(field_.graph().steps.size());
        std::fill_n(limits_ = field_.limit_tables_.take(size), size, nullptr);
        limited_ = field_.lists_.take(size);
    }
    auto*& row = limits_[i];
    if (!row) {
        row = field_.limits_.take(1);
        *row = {{}, {}, field_.samples_.take(count_), field_.samples_.take(count_)};
        limited_[limitations_++] = i;
    }
    if (level) {
        if (!row->done.any()) {
            const auto [least, most] = field_.hull(i, x_, z_);
            std::fill_n(row->low, count_, least);
            std::fill_n(row->high, count_, most);
            row->done = Mask::range(0, count_);
        }
        return {row->low, row->high};
    }
    if (kind_ == Kind::cell && row->precision != field_.precision_) {
        row->done = {};
        row->precision = field_.precision_;
    }
    auto missing = want.without(row->done);
    row->done |= missing;
    if (exact) {
        // A value is its own bound, also where an estimate stood before it.
        auto known = want;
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
            const int first = y_ + i * stride_, last = first + stride_ - (kind_ == Kind::hull ? 0 : 1);
            auto [least, most] = std::minmax({gradient(e, first), gradient(e, last)});
            // The end point is a sum, which can pass the constant above it by a rounding.
            if (e.to >= first && e.to <= last) std::tie(least, most) = std::minmax({least, most, gradient(e, static_cast<int>(e.to))});
            return Ends{least, most};
        });
    }
    if (e.op == Op::blended && kind_ == Kind::corner) {
        std::array<double, Mask::capacity> y, least, most;
        std::size_t count{};
        want.each([&](int i) { y[count++] = y_ + i * stride_; });
        field_.graph().terrain->estimate(x_, {y.data(), count}, z_, field_.graph().blends[e.resource], least.data(), most.data());
        count = 0;
        want.each([&](int i) {
            low[i] = least[count];
            high[i] = most[count++];
        });
        return;
    }
    if (!composed(e)) return set([&](int) { return Ends{e.least, e.most}; });
    if (e.op == Op::grid && kind_ == Kind::cell) return field_.enclose(e.resource, x_, z_, want, low, high);
    if (e.op == Op::grid && kind_ == Kind::layer) {
        const auto around = judge_->bounds(e.a, want);
        return set([&](int i) { return loosened(around.low[i], around.high[i]); });
    }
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
    for (int i = 0; i < graph.height; i += stride) rise_.push_back(i / static_cast<double>(graph.height));
    for (int i = 0; i < graph.width; i += stride) across_.push_back(i / static_cast<double>(graph.width));
    tile_lines_.reserve(static_cast<std::size_t>(tiles_ * tiles_));
    for (int i = 0; i < tiles_ * tiles_; ++i) tile_lines_.emplace_back(*this, Line::Kind::tile, 1, 1);
    if (graph.grids.empty() || !extent) return;
    const int across = corners_ * corners_, rows = 2 * corners_;
    foot_lines_.reserve(static_cast<std::size_t>(across));
    for (int i = 0; i < across; ++i) foot_lines_.emplace_back(*this, Line::Kind::point, 1, 1);
    corner_lines_.reserve(static_cast<std::size_t>(rows));
    for (int i = 0; i < rows; ++i)
        corner_lines_.emplace_back(*this, Line::Kind::corner, graph.shape.height / graph.height + 1, graph.height);
}

Bounds Field::range(int step) {
    auto& [low, high] = ranges_[static_cast<std::size_t>(step)];
    if (!low) {
        const int count = graph_.grids.empty() ? Mask::capacity : graph_.shape.height / graph_.height + 1;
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
    auto& line = corner_lines_[static_cast<std::size_t>(modulo(z / graph_.width, 2) * corners_ + modulo(x / graph_.width, corners_))];
    if (line.place() == contracts::ChunkPos{x, z}) return line;
    if (seams_) leave(line);
    line.move(x, graph_.shape.min_y, z);
    if (seams_ && (x % 16 == 0 || z % 16 == 0))
        if (const auto known = seams_->find({x / graph_.width, z / graph_.width})) line.adopt(known);
    return line;
}

std::pair<double, double> Field::hull(int step, int x, int z) {
    double least = std::numeric_limits<double>::infinity(), most = -least;
    for (int dz = 0; dz <= 16; dz += graph_.width) for (int dx = 0; dx <= 16; dx += graph_.width) {
        const double value = foot(x + dx, z + dz).need(step, Mask::range(0, 1))[0];
        least = std::min(least, value);
        most = std::max(most, value);
    }
    return {least, most};
}

Line& Field::foot(int x, int z) {
    auto& line = foot_lines_[static_cast<std::size_t>(modulo(z / graph_.width, corners_) * corners_ + modulo(x / graph_.width, corners_))];
    line.move(x, graph_.shape.min_y, z);
    return line;
}

void Field::leave(const Line& corner) const {
    if (const auto at = corner.place(); at && (at->x % 16 == 0 || at->z % 16 == 0))
        if (auto values = corner.publish()) seams_->keep({at->x / graph_.width, at->z / graph_.width}, std::move(values));
}

void Field::leave_corners() const {
    for (const auto& line : corner_lines_) leave(line);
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
            std::tie(least, most) = loosened(least, most);
            low[i] = begun ? std::min(low[i], least) : least;
            high[i] = begun ? std::max(high[i], most) : most;
        }});
        begun = true;
    }
}

// Interpolate along Y, then X, then Z.
void Field::interpolate(int grid, int x, int z, const Mask& cells, int base, double* out) {
    const int step = graph_.grids[static_cast<std::size_t>(grid)];
    Mask ends;
    cells.runs([&](int first, int last) { ends |= Mask::range(base + first, base + last + 1); });
    std::array<const double*, 4> corners;
    for (std::size_t i = 0; i < 4; ++i)
        corners[i] = corner(x + static_cast<int>(i % 2) * graph_.width, z + static_cast<int>(i / 2) * graph_.width).need(step, ends);
    const auto side = across_.size();
    std::array<double, 16> north, south;
    cells.each([&](int cell) {
        auto* to = out + static_cast<std::size_t>(cell) * rise_.size() * side * side;
        for (const double t : rise_) {
            std::array<double, 4> edge;
            for (std::size_t i = 0; i < 4; ++i) edge[i] = between(corners[i][base + cell], corners[i][base + cell + 1], t);
            for (std::size_t i = 0; i < side; ++i) north[i] = between(edge[0], edge[1], across_[i]);
            for (std::size_t i = 0; i < side; ++i) south[i] = between(edge[2], edge[3], across_[i]);
            for (const double w : across_) {
                for (std::size_t i = 0; i < side; ++i) to[i] = between(north[i], south[i], w);
                to += side;
            }
        }
    });
}

} // namespace circuit::server::density
