// SPDX-License-Identifier: AGPL-3.0-only
#include "surface_column.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include <bitset>

namespace circuit::server {
namespace {
using namespace density_json;
constexpr std::size_t max_height = 4096;
using Mask = std::bitset<max_height>;

void fields(const Json& value, std::size_t size) {
    if (value.kind() != Kind::object || value.members().size() != size) unsupported("surface fields");
}

bool boolean(const Json& value, std::string_view key) {
    const auto& child = field(value, key);
    if (child.kind() != Kind::boolean) unsupported(key);
    return child.as_bool();
}

struct Depth {
    int y, floor, ceiling;
};

class Surface {
public:
    Surface(const contracts::VersionBundle& bundle, std::span<const double> samples, std::string_view fill)
        : bundle_(bundle), blocks_(samples.size(), "minecraft:air"), depth_(samples.size()) {
        validate(fill);
        int run = 0;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            if (!std::isfinite(samples[i])) unsupported("non-finite density");
            if (samples[i] > 0.) {
                solid_.set(i);
                blocks_[i] = fill;
                ++run;
            } else run = 0;
            depth_[i] = {bundle.world.min_y + static_cast<int>(i), 0, run};
        }
        run = 0;
        for (auto i = samples.size(); i-- > 0;) {
            if (solid_[i]) ++run;
            else run = 0;
            depth_[i].floor = run;
        }
    }

    gameplay::FlatLayers compile(const Json& root) {
        apply(root, solid_, 0);
        gameplay::FlatLayers runs;
        for (auto block : blocks_) {
            if (runs.empty() || runs.back().block != block) runs.push_back({std::string(block), 1});
            else ++runs.back().height;
        }
        if (!runs.empty() && runs.back().block == "minecraft:air") runs.pop_back();
        if (auto expanded = gameplay::expand_flat_layers(bundle_, runs); !expanded) unsupported(expanded.error());
        return runs;
    }

private:
    const contracts::VersionBundle& bundle_;
    std::vector<std::string_view> blocks_;
    std::vector<Depth> depth_;
    Mask solid_;
    std::size_t budget_ = 1024;

    void validate(std::string_view id) const {
        if (id.size() > 64 || !id.starts_with("minecraft:") || id == "minecraft:air") unsupported("surface block");
        const gameplay::FlatLayer test{std::string(id), 1};
        if (!gameplay::expand_flat_layers(bundle_, {&test, 1})) unsupported(id);
    }

    const std::string& type(const Json& node, unsigned depth) {
        if (!budget_ || depth >= 48) unsupported("surface rule budget");
        --budget_;
        return text(node, "type");
    }

    template<class F>
    Mask match(F predicate) const {
        Mask result;
        for (std::size_t i = 0; i < depth_.size(); ++i)
            if (solid_[i] && predicate(depth_[i])) result.set(i);
        return result;
    }

    Mask condition(const Json& test, unsigned depth) {
        const auto& name = type(test, depth);
        if (name == "minecraft:not") {
            fields(test, 2);
            return solid_ & ~condition(field(test, "invert"), depth + 1);
        }
        if (name == "minecraft:biome") {
            fields(test, 2);
            const auto* registries = synced_registries(bundle_.schema.registries);
            const auto& list = field(test, "biome_is");
            if (!registries || list.kind() != Kind::array || list.items().size() > 256) unsupported("biome list");
            bool plains = false;
            for (const auto& entry : list.items()) {
                if (entry.kind() != Kind::string || !registry_index(*registries, "minecraft:worldgen/biome", entry.as_string()))
                    unsupported("biome");
                if (entry.as_string() == "minecraft:plains") plains = true;
            }
            return plains ? solid_ : Mask{};
        }
        if (name == "minecraft:stone_depth") {
            fields(test, 5);
            const auto& side = text(test, "surface_type");
            if (side != "floor" && side != "ceiling") unsupported("surface type");
            flag(test, "add_surface_depth", false);
            integer(test, "secondary_depth_range", 0, 0);
            const auto limit = 1 + integer(test, "offset", -4096, 4096);
            const bool floor = side == "floor";
            return match([&](Depth d) { return (floor ? d.floor : d.ceiling) <= limit; });
        }
        if (name == "minecraft:y_above") {
            fields(test, 4);
            integer(test, "surface_depth_multiplier", 0, 0);
            const bool include = boolean(test, "add_stone_depth");
            const auto& anchor = object(test, "anchor", 1);
            const auto& tag = anchor.members().front().first;
            int y = integer(anchor, tag, -4064, 4062);
            if (tag == "above_bottom") y = bundle_.world.min_y + y;
            else if (tag == "below_top") y = bundle_.world.min_y + bundle_.world.height - 1 - y;
            else if (tag != "absolute") unsupported("vertical anchor");
            return match([&](Depth d) { return d.y + (include ? d.floor : 0) >= y; });
        }
        if (name == "minecraft:water") {
            fields(test, 4);
            integer(test, "surface_depth_multiplier", 0, 0);
            integer(test, "offset", -4096, 4096);
            boolean(test, "add_stone_depth");
            // The caller rejects aquifers and any fluid above min_y.
            return solid_;
        }
        unsupported("spatial or unknown surface test");
    }

    // Return only the cells where a replacement occurred. A nested rule
    // that makes no choice lets the next sibling handle those cells.
    Mask apply(const Json& node, Mask available, unsigned depth) {
        const auto& name = type(node, depth);
        if (name == "minecraft:sequence") {
            fields(node, 2);
            const auto& entries = field(node, "sequence");
            if (entries.kind() != Kind::array || entries.items().size() > budget_) unsupported("surface sequence");
            Mask used;
            for (const auto& child : entries.items()) used |= apply(child, available & ~used, depth + 1);
            return used;
        }
        if (name == "minecraft:condition") {
            fields(node, 3);
            const auto matches = condition(field(node, "if_true"), depth + 1);
            return apply(field(node, "then_run"), available & matches, depth + 1);
        }
        if (name == "minecraft:block") {
            fields(node, 2);
            const auto& id = text(object(node, "result_state", 1), "Name");
            validate(id);
            for (std::size_t i = 0; i < blocks_.size(); ++i)
                if (available[i]) blocks_[i] = id;
            return available;
        }
        unsupported("spatial or unknown surface rule");
    }
};
} // namespace

std::expected<gameplay::FlatLayers, std::string> surface_column(
    const contracts::VersionBundle& bundle, const auth::Json& rule,
    std::string_view fill, std::span<const double> density) {
    if (density.size() != static_cast<std::size_t>(bundle.world.height) || density.empty() || density.size() > max_height)
        return std::unexpected("wrong density column height");
    try {
        return Surface(bundle, density, fill).compile(rule);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server
