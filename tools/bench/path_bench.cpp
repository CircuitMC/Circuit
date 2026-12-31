// SPDX-License-Identifier: AGPL-3.0-only
// Count the block probes of the rules themselves. A section cursor can
// serve many of these without asking the column store.
#include "resources.hpp"
#include "../../src/gameplay/cow_breeding.hpp"
#include "../../src/gameplay/ground_walk.hpp"
#include "../../tests/rules/navigation_pen.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::gameplay::detail;

using test::rules::Pen;

void sample(const VersionBundle& bundle, const char* name, auto run) {
    Pen field(bundle);
    bench::Resources counts;
    std::uint64_t digest = 0;
    for (int n = 0; n <= 64; ++n) {
        ++field.time;
        if (!n) {
            run(field, n);
            field.reads = field.columns = 0;
            continue;
        }
        bench::Collect collect(counts);
        digest = digest * 31 + run(field, n);
    }
    std::cout << bundle.id << ' ' << name << " digest=" << digest << " reads=" << field.reads
              << " columns=" << field.columns << " allocations=" << counts.allocations
              << " bytes=" << counts.allocated_bytes << '\n';
}
} // namespace

int main() {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        PathBody body;
        body.cost = usual_costs();
        body.near = usual_margins();
        sample(bundle, "food", [](Pen& field, int) {
            if (!animal::advance_breeding(field, field.cow.id, 0, 0) ||
                !field.cow.animal().food_follow.active || field.cow.position.x != .5)
                throw std::runtime_error("cow did not follow the blocked player");
            return double_bits(field.cow.position.x) ^ double_bits(field.cow.velocity.y) ^ field.cow.own_random;
        });
        Entity spider{EntityKind::spider};
        spider.position = {0., 64., 1.};
        spider.on_ground = true;
        sample(bundle, "wall", [&](Pen& field, int) {
            Vec3 speed{};
            ++spider.tick_count;
            pursue_ground(field, spider, {1.4f, .9f, .3f, 16.}, {7, 64, 0}, spider.spider().yaw, speed, true);
            if (!(speed.x > 0.)) throw std::runtime_error("lost wall pressure");
            return double_bits(speed.x) ^ double_bits(speed.z);
        });
        sample(bundle, "steps", [&](Pen& field, int n) {
            const BlockPos start{-3, 64, n};
            const auto floor = foothold(field, body, start);
            const auto step = way_step(field, body, start, 1, 0);
            if (!floor || !step) throw std::runtime_error("missing floor");
            return double_bits(*floor) ^ step->z;
        });
        for (bool same : {true, false}) {
            sample(bundle, same ? "repeat" : "fresh", [&](Pen& field, int n) {
                const int z = same ? 0 : n + 1;
                const auto way = find_way(field, body, {-4, 64, z}, {6, 64, z});
                if (way.cells.back() != BlockPos{0, 64, z}) throw std::runtime_error("wrong endpoint");
                std::uint64_t result = way.expanded;
                for (auto p : way.cells) result = result * 31 + p.x + p.y + p.z;
                return result;
            });
        }
    }
}
