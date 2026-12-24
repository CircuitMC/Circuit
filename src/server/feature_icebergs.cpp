// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_caves.hpp"
#include <numbers>

namespace circuit::server::features {
namespace {
using namespace caves;

struct Berg {
    double cosine, sine;
    bool oval, capped;
    int height, depth, length, width, radius;

    explicit Berg(Stream& rng) {
        capped = rng.precise() > .7;
        const double turn = 2. * std::numbers::pi * rng.precise();
        cosine = std::cos(turn);
        sine = std::sin(turn);
        length = 7 + rng.below(5);
        width = 3 + rng.below(3);
        oval = rng.precise() > .7;
        height = oval ? 6 + rng.below(6) : 3 + rng.below(15);
        if (!oval && rng.precise() > .9) height += 7 + rng.below(19);
        depth = std::min(18, height + rng.below(11));
        const int spread = rng.below(7);
        radius = std::clamp(height + spread - rng.below(5), 0, 11);
    }

    double contour(int x, int y, int z, Stream& rng) const {
        const double a = cosine * x + sine * z;
        const double b = cosine * z - sine * x;
        if (oval) {
            const auto fall = y < 0 ? std::abs(y) / static_cast<double>(depth) : static_cast<double>(y) / height;
            const auto major = std::max(1., length * (1. - .65 * fall * fall));
            const auto minor = std::max(.5, width * (1. - .77 * fall * fall * fall));
            return (a * a) / (major * major) + (b * b) / (minor * minor) - 1.;
        }
        // Irregular circular peaks and the submerged keel taper at
        // different rates. Evaluate in source coordinates across seams.
        const auto h = height > 15 ? height - 4. : std::min(6., std::ceil(.5 * height));
        const auto r = y < 0 ? .5 * radius * (1. + static_cast<double>(y) / depth) :
            .5 * radius * std::max(0., 1. - y * y / (h * h));
        const double edge = std::max(0., r + rng.unit() - .25);
        return x * x + z * z - edge * edge;
    }
};

struct Iceberg {
    Slot ice, snow, air, water;
    bool replaceable(const Material& material) const {
        return material.air || material.name == "snow" || material.name == "water" ||
               material.name == "ice" || material.name == "packed_ice" || material.name == "blue_ice" ||
               material.name == "snow_block";
    }
    bool operator()(Window& view, Site p, Stream& rng) const {
        const Berg berg(rng);
        p.y = view.plan.ground->sea_level();
        const int span = berg.oval ? berg.length : berg.radius;
        std::vector<Site> above;
        for (int x = -span; x <= span; ++x) for (int z = -span; z <= span; ++z) {
            for (int y = 0; y < berg.height; ++y) {
                view.consume();
                const double edge = berg.contour(x, y, z, rng);
                if (edge >= 0 || (edge > (berg.oval ? -.5 : -6.) && rng.unit() > .9f)) continue;
                auto q = shift(p, x, y, z);
                if (!replaceable(view.at(q))) continue;
                const bool cover = berg.capped && y >= berg.height * (.2 + .4 * rng.unit()) &&
                                   (berg.oval || rng.unit() > .05f);
                if (view.put(q, cover ? snow : ice)) above.push_back(q);
            }
        }
        for (int x = -span; x <= span; ++x) for (int z = -span; z <= span; ++z)
            for (int y = -1; y > -berg.depth; --y) {
                view.consume();
                const auto q = shift(p, x, y, z);
                if (berg.contour(x, y, z, rng) < 0 && replaceable(view.at(q))) view.put(q, ice);
            }
        const bool carved = rng.precise() < (berg.oval ? .9 : .3);
        if (carved && span > 1) {
            const auto slope = berg.oval ? std::atan2(berg.sine, berg.cosine) : rng.precise() * 2. * std::numbers::pi;
            const auto dx = std::cos(slope), dz = std::sin(slope);
            const auto side = rng.below(2) ? 1. : -1.;
            const auto reach = (berg.oval ? berg.width : .5 * span) * (.6 + .25 * rng.unit());
            const auto cut = std::max(1., reach * (.55 + .35 * rng.unit()));
            const auto floor = -1 - rng.below(std::max(1, berg.depth / 2));
            for (int x = -span; x <= span; ++x) for (int z = -span; z <= span; ++z) {
                const double a = (x * dx + z * dz) / (cut * 1.3);
                const double b = (z * dx - x * dz - side * reach) / cut;
                if (a * a + b * b >= 1) continue;
                for (int y = floor; y < berg.height; ++y) {
                    auto q = shift(p, x, y, z);
                    const auto slot = view.get(q);
                    if (slot == ice || slot == snow) view.put(q, y < 0 ? water : air);
                }
            }
        }
        for (auto q : above) {
            if (view.at(q).air) continue;
            unsigned exposed{};
            for (auto d : sides) exposed += view.at(q.relative(d)).air;
            if (view.at(up(q, -1)).air || exposed >= 3) view.put(q, air);
        }
        return true;
    }
};
} // namespace

Action Compiler::icebergs(std::string_view id, const Json& data) const {
    if (id != "minecraft:iceberg") return {};
    fields(data, 1);
    const auto ice = state(field(data, "state"));
    const auto n = plan.materials[ice].name;
    if (n != "packed_ice" && n != "blue_ice") unsupported("iceberg material");
    return Iceberg{ice, block("minecraft:snow_block"), block("minecraft:air"), block("minecraft:water")};
}
} // namespace circuit::server::features
