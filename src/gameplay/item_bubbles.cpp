// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include "internal.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>
#include <optional>

// Items and falling blocks in bubble columns (bamboo_support, items_bubbles,
// items_bubbles_fast, items_bubbles_diagonal and falling_bubbles, recorded on
// both official servers). Each cell of a column that one meets on its move acts once, limits included, as it
// is met. Under more of the column a cell over magma takes 0.03 off the rise,
// down to -0.3, and one over soul sand adds 0.06, up to 0.7. A cell with air
// above takes the same 0.03 down to -0.9, or adds 0.1, and its splash makes
// eight nextDouble() draws. A move of a block or more meets every cell on its
// way but those it starts in; a shorter one only those where it ends.
namespace circuit::gameplay::detail::growth {
namespace {
using contracts::BlockPos;
using contracts::Direction;

class Ride {
public:
    Ride(RuleContext& ctx, double size, double& rise) : ctx_(ctx), size_(size), rise_(rise) {}

    void segment(Vec3 from, Vec3 to) {
        const Vec3 d{to.x - from.x, to.y - from.y, to.z - from.z};
        if (d.x * d.x + d.y * d.y + d.z * d.z >= 0.99998f) crossings(from, d);
        const auto box = contact(to);
        const auto [low, high] = Cells{contracts::block_of({box.min_x, box.min_y, box.min_z}),
                                       contracts::block_of({box.max_x, box.max_y, box.max_z})};
        for (auto z = low.z; z <= high.z; ++z)
            for (auto y = low.y; y <= high.y; ++y)
                for (auto x = low.x; x <= high.x; ++x) touch({x, y, z});
        previous_ = {low, high};
    }

private:
    struct Cells {
        BlockPos low, high;
        bool contains(BlockPos p) const {
            return low.x <= p.x && p.x <= high.x && low.y <= p.y && p.y <= high.y && low.z <= p.z && p.z <= high.z;
        }
    };

    [[nodiscard]] physics::Aabb contact(Vec3 p) const { return physics::box_at(p, size_, size_).deflate(1.0e-5); }

    // The box's lower corner goes from one grid plane to the next. A step
    // passes at least one plane, so the speed limit bounds the walk.
    void crossings(Vec3 from, Vec3 d) {
        const auto box = contact(from);
        auto low = contracts::block_of({box.min_x, box.min_y, box.min_z});
        const auto next = [](double start, double delta, int index) {
            return delta == 0.0 ? 1.0 : ((delta > 0.0 ? index + 1 : index) - start) / delta;
        };
        constexpr int limit = 3 * (static_cast<int>(max_entity_speed) + 1);
        for (int step = 0; step < limit; ++step) {
            const auto tx = next(box.min_x, d.x, low.x), ty = next(box.min_y, d.y, low.y), tz = next(box.min_z, d.z, low.z);
            const auto t = std::min({tx, ty, tz});
            if (t >= 1.0) break;
            if (t == tx) low.x += d.x > 0.0 ? 1 : -1;
            if (t == ty) low.y += d.y > 0.0 ? 1 : -1;
            if (t == tz) low.z += d.z > 0.0 ? 1 : -1;
            if (t == 0.0) continue;
            const auto high = contracts::block_of({box.max_x + t * d.x, box.max_y + t * d.y, box.max_z + t * d.z});
            for (auto x = low.x; x <= high.x; ++x)
                for (auto y = low.y; y <= high.y; ++y)
                    for (auto z = low.z; z <= high.z; ++z) touch({x, y, z});
            previous_ = {low, high};
        }
    }

    void touch(BlockPos p) {
        // Along a move a cell met before is also in the box before this one.
        if ((previous_ && previous_->contains(p)) || !ctx_.world().contains_y(p.y)) return;
        const auto s = ctx_.block(p);
        if (!is_bubble_column(s)) return;
        const auto above = p.relative(Direction::up);
        const bool surface = !ctx_.world().contains_y(above.y) || ctx_.block(above).is_air();
        if (bubble_drags(s)) rise_ = std::max(surface ? -0.9 : -0.3, rise_ - 0.03);
        else rise_ = std::min(surface ? 1.8 : 0.7, rise_ + (surface ? 0.1 : 0.06));
        for (int i = 0; surface && i < 8; ++i) (void)ctx_.random_double();
    }

    RuleContext& ctx_;
    double size_;
    double& rise_;
    std::optional<Cells> previous_;
};
} // namespace

void ride_bubbles(RuleContext& ctx, Vec3 from, Vec3 to, double size, double& rise) {
    Ride ride(ctx, size, rise);
    if (ctx.bundle().schema.content_release != "1.21.8" || from == to) {
        ride.segment(from, to);
        return;
    }
    // 1.21.8 goes along the axes: down or up first, then the longer way.
    const Vec3 upright{from.x, to.y, from.z};
    const Vec3 turn = std::abs(to.x - from.x) >= std::abs(to.z - from.z) ? Vec3{to.x, to.y, from.z} : Vec3{from.x, to.y, to.z};
    auto p = from;
    for (const auto& target : {upright, turn, to}) {
        if (target != p) ride.segment(p, target);
        p = target;
    }
}

} // namespace circuit::gameplay::detail::growth
