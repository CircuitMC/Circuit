// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <array>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

bool substrate(Window& view, Site below) {
    const auto& m = view.at(below);
    return m.solid && m.name != "magma_block" && !m.name.ends_with("_ice");
}

Action kelp(const Compiler& c) {
    auto& materials = c.plan.materials;
    const auto stem = c.block("minecraft:kelp_plant");
    const auto top = c.block("minecraft:kelp");
    std::array<Slot, 4> tips{};
    for (int i = 0; i < 4; ++i) tips[i] = materials.alter(top, "age", std::to_string(20 + i));
    return [stem, tips](Window& view, Site p, Stream& rng) {
        p.y = view.top(p, Surface::ocean);
        if (view.at(p).name != "water") return false;
        const int length = 2 + rng.below(10);
        if (!substrate(view, p.relative(Direction::down))) return false;
        int height{};
        // A kelp tip stays below a covering layer of water. A shallow
        // shelf shortens the stem rather than stranding an unheaded plant.
        while (height < length && view.at(p.relative(Direction::up, height + 1)).name == "water") ++height;
        if (!height) return false;
        for (int i = 0; i < height - 1; ++i) view.put(p.relative(Direction::up, i), stem);
        view.put(p.relative(Direction::up, height - 1), tips[rng.below(4)]);
        return true;
    };
}

Site scatter(Stream& rng, Site p) {
    return {p.x + rng.difference(7), p.y, p.z + rng.difference(7)};
}

Action grass(const Compiler& c, float probability) {
    auto& table = c.plan.materials;
    auto single = c.block("minecraft:seagrass");
    auto tall = c.block("minecraft:tall_seagrass");
    auto lower = table.alter(tall, "half", "lower");
    auto upper = table.alter(tall, "half", "upper");
    return [single, lower, upper, probability, precise = c.plan.biomes.placement](Window& view, Site p, Stream& rng) {
        auto spot = scatter(rng, p);
        spot.y = view.top(spot, Surface::ocean);
        if (view.at(spot).name != "water") return false;
        const bool pair = (precise ? rng.precise() : rng.unit()) < probability;
        if (!substrate(view, spot.relative(Direction::down))) return false;
        if (!pair) return view.put(spot, single);
        const auto above = spot.relative(Direction::up);
        if (view.at(above).name != "water") return false;
        view.put(spot, lower);
        view.put(above, upper);
        return true;
    };
}

Action pickles(const Compiler& c, Draw count) {
    auto base = c.block("minecraft:sea_pickle");
    std::array<Slot, 4> sizes{};
    for (int i = 0; i < 4; ++i) sizes[i] = c.plan.materials.alter(base, "pickles", std::to_string(i + 1));
    return [count = std::move(count), sizes](Window& view, Site p, Stream& rng) {
        const int n = count(rng);
        bool changed{};
        for (int i = 0; i < n; ++i) {
            view.consume();
            auto q = scatter(rng, p);
            q.y = view.top(q, Surface::ocean);
            const auto slot = sizes[rng.below(4)];
            if (view.at(q).name == "water" && view.at(q.relative(Direction::down)).solid)
                changed |= view.put(q, slot);
        }
        return changed;
    };
}

Action magma(const Compiler& c, const Json& data) {
    const auto search = integer(data, "floor_search_range", 0, 512);
    const auto radius = integer(data, "placement_radius_around_floor", 0, 32);
    const auto probability = static_cast<float>(number(data, "placement_probability_per_valid_position", 0, 1));
    const auto slot = c.block("minecraft:magma_block");
    // The drawn cell counts as the first of the searched ones.
    const int reach = c.plan.biomes.placement ? search - 1 : search;
    return [reach, radius, probability, slot](Window& view, Site p, Stream& rng) {
        if (view.at(p).name != "water") return false;
        int depth{};
        while (depth < reach && view.at(p).name == "water") {
            p = p.relative(Direction::down);
            ++depth;
        }
        const auto rock = [&](Site q) {
            const auto& m = view.at(q);
            return !m.air && m.name != "water";
        };
        if (!rock(p)) return false;
        bool changed{};
        for (int z = -radius; z <= radius; ++z)
            for (int y = -radius; y <= radius; ++y)
                for (int x = -radius; x <= radius; ++x) {
                    view.consume();
                    const Site q{p.x + x, p.y + y, p.z + z};
                    if (rng.unit() > probability || !rock(q) || !rock(q.relative(Direction::down))) continue;
                    if (std::ranges::all_of(contracts::horizontal_directions, [&](Direction d) { return rock(q.relative(d)); }))
                        changed |= view.put(q, slot);
                }
        return changed;
    };
}
} // namespace

Action Compiler::aquatic(std::string_view id, const Json& data) const {
    const auto n = data.members().size();
    if (id == "minecraft:kelp" && n == 0) return kelp(*this);
    if (id == "minecraft:seagrass" && n == 1)
        return grass(*this, static_cast<float>(number(data, "probability", 0, 1)));
    if (id == "minecraft:sea_pickle" && n == 1) return pickles(*this, provider(field(data, "count"), 0, 4096));
    if (id == "minecraft:underwater_magma" && n == 3) return magma(*this, data);
    return {};
}
} // namespace circuit::server::features
