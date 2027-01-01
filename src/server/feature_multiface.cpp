// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_faces.hpp"

namespace circuit::server::features {
namespace {
using namespace caves;

struct Multiface {
    Faces faces;
    Names allowed;
    std::vector<Direction> support;
    int range;
    float extra;
    bool near; // revision `placement`

    Multiface(const Compiler& c, const Json& data)
        : faces(c, text(data, "block")), allowed(c.names(field(data, "can_be_placed_on"))),
          range(data.find("search_range") ? integer(data, "search_range", 1, 64) : 10),
          extra(data.find("chance_of_spreading") ? chance(data, "chance_of_spreading") : .5f), near(c.plan.biomes.placement) {
        fields(data, 2u + (data.find("search_range") != nullptr) + (data.find("chance_of_spreading") != nullptr) +
            (data.find("can_place_on_ceiling") != nullptr) + (data.find("can_place_on_floor") != nullptr) +
            (data.find("can_place_on_wall") != nullptr));
        if (option(data, "can_place_on_ceiling")) support.push_back(Direction::up);
        if (option(data, "can_place_on_floor")) support.push_back(Direction::down);
        if (option(data, "can_place_on_wall"))
            support.insert(support.end(), sides.begin(), sides.end());
        if (near) std::ranges::sort(support, {}, [](Direction side) {
            constexpr std::array order{Direction::up, Direction::down, Direction::north, Direction::east, Direction::south, Direction::west};
            return std::ranges::find(order, side) - order.begin();
        });
        if (support.empty()) unsupported("multiface orientation");
    }

    bool attach(Window& view, Site p, const std::vector<Direction>& order, Stream& rng) const {
        for (auto face : order) {
            if (!faces.set(view, p, face, &allowed)) continue;
            if (rng.unit() < extra) faces.extend(view, p, face, rng);
            return true;
        }
        return false;
    }

    bool operator()(Window& view, Site p, Stream& rng) const {
        if (!Faces::open(view.at(p))) return false;
        auto order = support;
        mix(order, rng);
        if (attach(view, p, order, rng)) return true;
        for (auto dir : order) {
            auto candidates = support;
            std::erase(candidates, contracts::opposite(dir));
            mix(candidates, rng);
            auto next = p;
            // The official search looks at the cell beside the start alone,
            // however long its range (recorded with glow lichen).
            for (int i = 0; i < (near ? std::min(range, 1) : range); ++i) {
                view.consume();
                next = next.relative(dir);
                if (!view.inside(next)) break;
                const auto& cell = view.at(next);
                if (!Faces::open(cell) && cell.name != faces.name) break;
                if (attach(view, next, candidates, rng)) return true;
            }
        }
        return false;
    }
};
} // namespace

Action Compiler::multiface(std::string_view id, const Json& data) const {
    if (id != "minecraft:multiface_growth") return {};
    return Multiface(*this, data);
}
} // namespace circuit::server::features
