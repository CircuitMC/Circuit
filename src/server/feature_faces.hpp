// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "feature_caves.hpp"
#include <utility>

namespace circuit::server::features::caves {
template<typename T>
inline void mix(T& order, Stream& rng) {
    for (int size = static_cast<int>(order.size()); size > 1; --size)
        std::swap(order[size - 1], order[rng.below(size)]);
}

struct Faces {
    std::array<Slot, 128> state{};
    std::map<Slot, unsigned> bits;
    std::string_view name;

    Faces(const Compiler& c, std::string_view id) {
        if (id != "minecraft:glow_lichen" && id != "minecraft:sculk_vein")
            unsupported("multiface block");
        constexpr std::array labels{"down", "up", "north", "south", "west", "east", "waterlogged"};
        std::array<gameplay::registry::Property, 7> fields;
        for (unsigned i = 1; i < state.size(); ++i) {
            if (i == 64) continue;
            for (unsigned k = 0; k < fields.size(); ++k)
                fields[k] = {labels[k], (i & (1U << k)) ? "true" : "false"};
            state[i] = c.plan.materials.add(c.plan.release, id, fields);
            bits.emplace(state[i], i);
        }
        name = c.plan.materials[state[1]].name;
    }

    static bool open(const Material& cell) {
        return cell.air || cell.block == gameplay::blocks::water_source();
    }

    bool set(Window& view, Site p, Direction face, const Names* base = nullptr) const {
        if (!view.inside(p)) return false;
        const auto current = view.get(p);
        const auto& cell = view.plan.materials[current];
        const auto old = bits.find(current);
        if (old == bits.end() && !open(cell)) return false;
        const auto layout = old != bits.end() ? old->second : cell.water ? 64U : 0U;
        const auto bit = 1U << std::to_underlying(face);
        if (layout & bit) return false;
        const auto& block = view.at(p.relative(face));
        if ((base && !base->contains(block.name)) ||
            !gameplay::registry::face_covered(block.raw, contracts::opposite(face))) return false;
        return view.put(p, state[layout | bit]);
    }

    bool extend(Window& view, Site p, Direction from, Stream& rng) const {
        auto order = contracts::all_directions;
        mix(order, rng);
        for (auto to : order) {
            if (to == from || to == contracts::opposite(from)) continue;
            const Site edge = p.relative(to);
            if (set(view, p, to) || set(view, edge, from) ||
                set(view, edge.relative(from), contracts::opposite(to))) return true;
        }
        return false;
    }
};
} // namespace circuit::server::features::caves
