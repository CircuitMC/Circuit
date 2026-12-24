// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <charconv>
#include <limits>
#include <map>

namespace circuit::server::features {
namespace {
using namespace density_json;
namespace registry = gameplay::registry;

State weighted(const Compiler& compiler, const Json& list) {
    if (list.kind() != Kind::array || list.items().empty() || list.items().size() > 4096)
        unsupported("weighted feature states");
    std::vector<std::pair<int, Slot>> table;
    StateMask values;
    int total = 0;
    for (const auto& item : list.items()) {
        if (item.kind() != Kind::object || item.members().size() != 2) unsupported("weighted feature state");
        const auto slot = compiler.state(field(item, "data"));
        total += integer(item, "weight", 1, std::numeric_limits<int>::max() - total);
        table.emplace_back(total, slot);
        values.set(slot);
    }
    return {[table = std::move(table), total](Stream& stream, Site) {
        const int index = stream.below(total);
        for (auto [end, slot] : table) if (index < end) return slot;
        throw std::logic_error("invalid cumulative feature weights");
    }, values};
}

State randomized(const Compiler& compiler, const Json& data, int depth) {
    auto base = compiler.palette(field(data, "source"), depth + 1);
    const auto& key = text(data, "property");
    struct Row { int min; std::vector<Slot> ids; };
    std::map<Slot, Row> rows;
    int minimum = std::numeric_limits<int>::min(), maximum = std::numeric_limits<int>::max();
    auto& palette = compiler.plan.materials;
    for (std::size_t slot = 0; slot < base.values.size(); ++slot) {
        if (!base.values[slot]) continue;
        const auto b = registry::block(*registry::block_of(palette[slot].raw));
        int low = 1048577, high = -1048577;
        for (auto i = b.first_state; i < b.first_state + b.state_count; ++i) {
            const auto props = registry::properties(i);
            const auto it = std::ranges::find(props, key, &registry::Property::first);
            if (it == props.end()) unsupported("missing randomized property");
            const auto& value = it->second;
            int n{};
            const auto result = std::from_chars(value.data(), value.data() + value.size(), n);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
                unsupported("noninteger randomized property");
            low = std::min(low, n);
            high = std::max(high, n);
        }
        minimum = std::max(minimum, low);
        maximum = std::min(maximum, high);
    }
    auto draw = provider(field(data, "values"), minimum, maximum);
    StateMask values;
    for (std::size_t slot = 0; slot < base.values.size(); ++slot) {
        if (!base.values[slot]) continue;
        auto& row = rows[slot];
        row.min = minimum;
        for (int i = minimum; i <= maximum; ++i) {
            auto variant = palette.alter(slot, key, std::to_string(i));
            row.ids.push_back(variant);
            values.set(variant);
        }
    }
    return {[base = std::move(base), draw = std::move(draw), rows = std::move(rows)](Stream& r, Site p) {
        const auto& row = rows.at(base(r, p));
        return row.ids[draw(r) - row.min];
    }, values};
}

struct Field {
    TerrainNoise bank;
    float scale;
    double sample(Site p) const {
        // The product keeps single precision. It decides choices near an edge
        // of the palette, where a second sample lies far from the origin.
        return bank.sample(static_cast<float>(p.x) * scale, static_cast<float>(p.y) * scale,
                           static_cast<float>(p.z) * scale);
    }
};

Field noise(const Json& data, bool slow) {
    const auto n = number(data, "seed", -9007199254740991., 9007199254740991.);
    if (std::trunc(n) != n) unsupported("feature noise seed");
    auto bank = TerrainNoise::compile(static_cast<std::int64_t>(n), "minecraft:provider",
                                      field(data, slow ? "slow_noise" : "noise"), NoiseRandom::provider);
    if (!bank) unsupported(bank.error());
    const float scale = static_cast<float>(number(data, slow ? "slow_scale" : "scale", 1e-15, 1e6));
    return {std::move(*bank), scale};
}

int index(double n, int count) {
    return static_cast<int>(std::clamp(.5 * (n + 1.), 0., .99999999) * count);
}

State spatial(const Compiler& compiler, const Json& data, bool dual, bool threshold) {
    StateMask values;
    const auto states = [&](std::string_view name) {
        const auto& array = field(data, name);
        if (array.kind() != Kind::array || array.items().empty() || array.items().size() > 4096)
            unsupported("noise palette");
        std::vector<Slot> result;
        for (const auto& item : array.items()) {
            const auto id = compiler.state(item);
            result.push_back(id);
            values.set(id);
        }
        return result;
    };
    auto fast = noise(data, false);
    if (threshold) {
        const auto edge = static_cast<float>(number(data, "threshold", -1., 1.));
        const auto chance = static_cast<float>(number(data, "high_chance", 0., 1.));
        const auto def = compiler.state(field(data, "default_state"));
        values.set(def);
        auto low = states("low_states"), high = states("high_states");
        return {[fast = std::move(fast), edge, chance, def, low = std::move(low), high = std::move(high)]
                (Stream& stream, Site p) {
            if (fast.sample(p) < edge) return low[stream.below(static_cast<int>(low.size()))];
            if (stream.unit() < chance) return high[stream.below(static_cast<int>(high.size()))];
            return def;
        }, values};
    }
    auto options = states("states");
    if (!dual) return {[fast = std::move(fast), options = std::move(options)](Stream&, Site p) {
        return options[index(fast.sample(p), static_cast<int>(options.size()))];
    }, values};
    auto slow = noise(data, true);
    const auto& range = array(data, "variety", 2);
    const auto lo = range[0].as_number(), hi = range[1].as_number();
    if (range[0].kind() != Kind::number || range[1].kind() != Kind::number || lo < 1. || hi < lo || hi > 64. ||
        std::trunc(lo) != lo || std::trunc(hi) != hi) unsupported("dual noise variety");
    return {[fast = std::move(fast), slow = std::move(slow), options = std::move(options),
             a = static_cast<int>(lo), b = static_cast<int>(hi)](Stream&, Site p) {
        const int n = a + index(slow.sample(p), b - a + 1);
        const int choice = index(fast.sample(p), n);
        p.x += 54545 * choice;
        p.z += 34234 * choice;
        return options[index(slow.sample(p), static_cast<int>(options.size()))];
    }, values};
}
} // namespace

State Compiler::palette(const Json& data, int depth) const {
    if (depth > 12) unsupported("nested state providers");
    const auto& type = text(data, "type");
    const auto count = data.members().size();
    if (type == "minecraft:simple_state_provider" && count == 2) {
        const auto id = state(field(data, "state"));
        return {[id](Stream&, Site) { return id; }, StateMask{}.set(id)};
    }
    if (type == "minecraft:weighted_state_provider" && count == 2) return weighted(*this, field(data, "entries"));
    if (type == "minecraft:rotated_block_provider" && count == 2) {
        const auto id = state(field(data, "state"));
        std::array<Slot, 3> axes{};
        StateMask values;
        for (int i = 0; i < 3; ++i) {
            axes[i] = plan.materials.alter(id, "axis", std::string_view("xyz").substr(i, 1));
            values.set(axes[i]);
        }
        return {[axes](Stream& r, Site) { return axes[r.below(3)]; }, values};
    }
    if (type == "minecraft:randomized_int_state_provider" && count == 4) return randomized(*this, data, depth);
    if (type == "minecraft:noise_provider" && count == 5) return spatial(*this, data, false, false);
    if (type == "minecraft:dual_noise_provider" && count == 8) return spatial(*this, data, true, false);
    if (type == "minecraft:noise_threshold_provider" && count == 9) return spatial(*this, data, false, true);
    unsupported("feature state provider");
}

} // namespace circuit::server::features
