// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>
#include <optional>

namespace circuit::gameplay::detail {

// The cells a body meets as it moves, for the blocks that act on what is in
// them (boat_columns, inside_blocks, over_webs). A short move meets the cells of
// its end; a move of a block or more also those it crosses on its way. Each cell
// is visited once in a pass.
template <class Touch>
class BlockPath {
public:
    BlockPath(RuleContext& ctx, double width, double height, Touch& touch)
        : ctx_(ctx), width_(width), height_(height), touch_(touch) {}

    void segment(contracts::Vec3 from, contracts::Vec3 to) {
        const contracts::Vec3 d{to.x - from.x, to.y - from.y, to.z - from.z};
        // The two official servers distinguish squared displacements
        // 1e-13 to either side of this single-precision threshold.
        if (d.x * d.x + d.y * d.y + d.z * d.z >= 0.99998f) crossings(from, d);
        const auto box = contact_box(to);
        visit({contracts::block_of({box.min_x, box.min_y, box.min_z}),
               contracts::block_of({box.max_x, box.max_y, box.max_z})}, false);
    }

private:
    struct Cells {
        BlockPos low, high;

        bool contains(BlockPos p) const {
            return low.x <= p.x && p.x <= high.x && low.y <= p.y && p.y <= high.y && low.z <= p.z && p.z <= high.z;
        }
    };

    physics::Aabb contact_box(contracts::Vec3 position) const {
        return physics::box_at(position, width_, height_).deflate(1.0e-5);
    }

    // Follow the lower corner from one grid plane to the next. At a
    // simultaneous crossing, enter all the new cells in a single step.
    void crossings(contracts::Vec3 from, contracts::Vec3 d) {
        const auto box = contact_box(from);
        auto low = contracts::block_of({box.min_x, box.min_y, box.min_z});
        const auto next = [](double start, double delta, int index) {
            if (delta == 0.0) return 1.0;
            const auto plane = delta > 0.0 ? index + 1 : index;
            return (plane - start) / delta;
        };
        // Each step consumes at least one plane. Even at maximum speed
        // the work is linear in the distance.
        constexpr int limit = 3 * (static_cast<int>(max_entity_speed) + 1);
        for (int step = 0; step < limit; ++step) {
            const auto tx = next(box.min_x, d.x, low.x);
            const auto ty = next(box.min_y, d.y, low.y);
            const auto tz = next(box.min_z, d.z, low.z);
            const auto t = std::min({tx, ty, tz});
            if (t >= 1.0) break;
            if (t == tx) low.x += d.x > 0.0 ? 1 : -1;
            if (t == ty) low.y += d.y > 0.0 ? 1 : -1;
            if (t == tz) low.z += d.z > 0.0 ? 1 : -1;
            if (t == 0.0) continue;
            const auto high = contracts::block_of({box.max_x + t * d.x, box.max_y + t * d.y, box.max_z + t * d.z});
            visit({low, high}, true);
        }
    }

    void visit(Cells box, bool crossing) {
        const auto touch = [&](BlockPos p) {
            // Each coordinate is monotone throughout a pass. A repeated
            // cell must therefore also be in the immediately preceding box.
            if ((previous_ && previous_->contains(p)) || !ctx_.world().contains_y(p.y)) return;
            touch_(p, ctx_.block(p));
        };
        // Mixed columns reveal Z changing fastest at a crossing and X
        // changing fastest at the endpoint.
        const auto [low, high] = box;
        if (crossing) {
            for (auto x = low.x; x <= high.x; ++x)
                for (auto y = low.y; y <= high.y; ++y)
                    for (auto z = low.z; z <= high.z; ++z) touch({x, y, z});
        } else {
            for (auto z = low.z; z <= high.z; ++z)
                for (auto y = low.y; y <= high.y; ++y)
                    for (auto x = low.x; x <= high.x; ++x) touch({x, y, z});
        }
        previous_ = box;
    }

    RuleContext& ctx_;
    double width_, height_;
    Touch& touch_;
    std::optional<Cells> previous_;
};

// The cells reached between the start and the end of a tick.
template <class Touch>
void cells_reached(RuleContext& ctx, contracts::Vec3 from, contracts::Vec3 to, double width, double height, Touch& touch) {
    BlockPath<Touch>(ctx, width, height, touch).segment(from, to);
}

// The cells one move leads through. On 1.21.8 it follows the collision axes,
// vertically first and then along the larger horizontal movement.
template <class Touch>
void cells_moved_through(RuleContext& ctx, contracts::Vec3 from, contracts::Vec3 to, double width, double height, Touch& touch) {
    BlockPath<Touch> path(ctx, width, height, touch);
    if (ctx.bundle().schema.content_release != "1.21.8" || from == to) {
        path.segment(from, to);
        return;
    }
    auto p = from;
    const auto move = [&](contracts::Vec3 target) {
        if (target != p) path.segment(p, target);
        p = target;
    };
    move({from.x, to.y, from.z});
    if (std::abs(to.x - from.x) >= std::abs(to.z - from.z)) move({to.x, to.y, from.z});
    else move({from.x, to.y, to.z});
    move(to);
}

// A body off the ground that falls fast enough along the side of a honey block
// slides: it falls slowly from there on. The honey is what it met during the
// move, the side and the speed are those at its end. Creatures and vehicles
// draw twice from the level's random for the sound and the particles (TNT too);
// items, orbs and arrows do not (honey_slides). Returns whether it slid.
bool slide_on_honey(RuleContext& ctx, const Entity& e, contracts::Vec3 from, contracts::Vec3 to, contracts::Vec3& velocity,
                    double width, double height, bool in_move);

// Whether a web or powder snow holds a body that is not living at `position`.
bool caught(RuleContext& ctx, const Entity& e, contracts::Vec3 position);

} // namespace circuit::gameplay::detail
