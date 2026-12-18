// SPDX-License-Identifier: AGPL-3.0-only
#include "surface_column.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include "terrain_noise.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace density_json;
constexpr std::size_t max_height = 4096, max_noises = 16;

void fields(const Json& value, std::size_t size) {
    if (value.kind() != Kind::object || value.members().size() != size) unsupported("surface fields");
}

bool boolean(const Json& value, std::string_view key) {
    const auto& child = field(value, key);
    if (child.kind() != Kind::boolean) unsupported(key);
    return child.as_bool();
}

int anchor(const Json& test, std::string_view key, contracts::WorldShape shape) {
    const auto& entry = object(test, key, 1);
    const auto& tag = entry.members().front().first;
    const int y = integer(entry, tag, -4064, 4062);
    if (tag == "above_bottom") return shape.min_y + y;
    if (tag == "below_top") return shape.min_y + shape.height - 1 - y;
    if (tag != "absolute") unsupported("vertical anchor");
    return y;
}

struct Depth {
    int y, floor, ceiling;
};

using Signals = std::array<double, max_noises>;
enum class Test { always, floor, ceiling, height, height_with_depth, noise, replace };

struct Step {
    Test test{Test::always};
    int value{};
    bool invert{};
    std::size_t skip{};
    double low{}, high{};

    bool match(Depth d, const Signals& samples) const {
        switch (test) {
        case Test::always: return true;
        case Test::floor: return d.floor <= value;
        case Test::ceiling: return d.ceiling <= value;
        case Test::height: return d.y >= value;
        case Test::height_with_depth: return d.y + d.floor >= value;
        case Test::noise: return samples[value] >= low && samples[value] <= high;
        case Test::replace: break;
        }
        throw std::logic_error("not a surface condition");
    }
};

struct Rules {
    contracts::WorldShape shape;
    std::vector<std::string> blocks;
    std::vector<TerrainNoise> noises;
    std::vector<Step> steps;

    int choose(Depth d, const Signals& signals) const {
        for (std::size_t i = 0; i < steps.size();) {
            const auto& step = steps[i];
            if (step.test == Test::replace) return step.value;
            i = step.match(d, signals) != step.invert ? i + 1 : step.skip;
        }
        return 1; // The original fill material.
    }

    // Measure every uninterrupted solid run from the unmodified input.
    // Pass the vertical profile or one X,Z stack of a complete column.
    template<class Emit>
    void visit(std::span<const double> density, int xz, const Signals& signals, Emit emit) const {
        const auto stride = density.size() / static_cast<std::size_t>(shape.height);
        auto solid = [&](int y) { return density[y * stride + xz] > 0.; };
        int y = 0;
        while (y < shape.height) {
            if (!solid(y)) {
                ++y;
                continue;
            }
            const auto begin = y;
            while (y < shape.height && solid(y)) ++y;
            for (auto at = begin; at < y; ++at) {
                const int id = choose({shape.min_y + at, y - at, at - begin + 1}, signals);
                emit(at * stride + xz, id);
            }
        }
    }
};

class Compiler {
public:
    Compiler(const contracts::VersionBundle& bundle, Rules& out,
             std::int64_t seed = 0, const SpatialSurface::Definitions* noises = nullptr,
             std::span<const std::string> biomes = {})
        : bundle_(bundle), out_(out), seed_(seed), definitions_(noises), biomes_(biomes) {}

    void compile(const Json& root, std::string_view fill) {
        out_.shape = bundle_.world;
        if (out_.shape.height <= 0 || static_cast<std::size_t>(out_.shape.height) > max_height)
            unsupported("surface height");
        material(fill);
        rule(root, 0);
        if (definitions_ && (out_.steps.size() > 128 || out_.blocks.size() > 255))
            unsupported("spatial surface budget");
    }

private:
    const contracts::VersionBundle& bundle_;
    Rules& out_;
    std::int64_t seed_;
    const SpatialSurface::Definitions* definitions_;
    std::span<const std::string> biomes_;
    std::map<std::string, int> named_;
    std::size_t budget_ = 1024;

    int material(std::string_view id) {
        if (id.size() > 64 || !id.starts_with("minecraft:") || id == "minecraft:air") unsupported("surface block");
        const auto existing = std::ranges::find(out_.blocks, id);
        if (existing != out_.blocks.end()) return static_cast<int>(existing - out_.blocks.begin()) + 1;
        const gameplay::FlatLayer test{std::string(id), 1};
        if (!gameplay::expand_flat_layers(bundle_, {&test, 1})) unsupported(id);
        out_.blocks.emplace_back(id);
        return static_cast<int>(out_.blocks.size());
    }

    int noise(const std::string& key) {
        if (!definitions_) unsupported("noise on a shared profile");
        if (auto seen = named_.find(key); seen != named_.end()) return seen->second;
        const auto found = definitions_->find(key);
        if (out_.noises.size() == max_noises || found == definitions_->end() || found->second.size() > 256 * 1024)
            unsupported("surface noise");
        const auto input = Json::parse(found->second);
        if (!input) unsupported("invalid surface noise");
        auto bank = TerrainNoise::compile(seed_, key, *input);
        if (!bank) unsupported(bank.error());
        const auto index = static_cast<int>(out_.noises.size());
        out_.noises.emplace_back(std::move(*bank));
        named_.emplace(key, index);
        return index;
    }

    const std::string& type(const Json& node, unsigned depth) {
        if (!budget_ || depth >= 48) unsupported("surface rule budget");
        --budget_;
        return text(node, "type");
    }

    Step condition(const Json& test, unsigned depth) {
        const auto& name = type(test, depth);
        if (name == "minecraft:not") {
            fields(test, 2);
            auto check = condition(field(test, "invert"), depth + 1);
            check.invert = !check.invert;
            return check;
        }
        if (name == "minecraft:biome") {
            fields(test, 2);
            const auto* registries = synced_registries(bundle_.schema.registries);
            const auto& list = field(test, "biome_is");
            if (!registries || list.kind() != Kind::array || list.items().size() > 256) unsupported("biome list");
            for (const auto& entry : list.items()) {
                if (entry.kind() != Kind::string || !registry_index(*registries, "minecraft:worldgen/biome", entry.as_string()))
                    unsupported("biome");
            }
            const auto selected = [&](std::string_view id) {
                return std::ranges::any_of(list.items(), [&](const auto& entry) { return entry.as_string() == id; });
            };
            const auto match = biomes_.empty() ? selected("minecraft:plains") : selected(biomes_.front());
            if (std::ranges::any_of(biomes_, [&](const auto& id) { return selected(id) != match; }))
                unsupported("surface rule requires per-block biome selection");
            return {Test::always, 0, !match};
        }
        if (name == "minecraft:stone_depth") {
            fields(test, 5);
            const auto& side = text(test, "surface_type");
            if (side != "floor" && side != "ceiling") unsupported("surface type");
            flag(test, "add_surface_depth", false);
            integer(test, "secondary_depth_range", 0, 0);
            return {side == "floor" ? Test::floor : Test::ceiling, 1 + integer(test, "offset", -4096, 4096)};
        }
        if (name == "minecraft:y_above") {
            fields(test, 4);
            integer(test, "surface_depth_multiplier", 0, 0);
            const bool include = boolean(test, "add_stone_depth");
            return {include ? Test::height_with_depth : Test::height, anchor(test, "anchor", bundle_.world)};
        }
        if (name == "minecraft:water") {
            fields(test, 4);
            integer(test, "surface_depth_multiplier", 0, 0);
            integer(test, "offset", -4096, 4096);
            boolean(test, "add_stone_depth");
            return {}; // Dry profiles have no water above the surface.
        }
        if (name == "minecraft:noise_threshold") {
            fields(test, 4);
            Step step{Test::noise, noise(text(test, "noise"))};
            step.low = number(test, "min_threshold", -1e6, 1e6);
            step.high = number(test, "max_threshold", -1e6, 1e6);
            if (step.low > step.high) unsupported("inverted surface thresholds");
            return step;
        }
        unsupported("surface test");
    }

    // Compile every branch, even those behind an unconditional result.
    // Failed tests skip only their own child. An empty child falls through
    // to its next sibling without claiming the cell.
    void rule(const Json& node, unsigned depth) {
        const auto& name = type(node, depth);
        if (name == "minecraft:sequence") {
            fields(node, 2);
            const auto& entries = field(node, "sequence");
            if (entries.kind() != Kind::array || entries.items().size() > budget_) unsupported("surface sequence");
            for (const auto& child : entries.items()) rule(child, depth + 1);
        } else if (name == "minecraft:condition") {
            fields(node, 3);
            const auto index = out_.steps.size();
            out_.steps.push_back(condition(field(node, "if_true"), depth + 1));
            rule(field(node, "then_run"), depth + 1);
            out_.steps[index].skip = out_.steps.size();
        } else if (name == "minecraft:block") {
            fields(node, 2);
            const auto& id = text(object(node, "result_state", 1), "Name");
            out_.steps.push_back({Test::replace, material(id)});
        } else unsupported("surface rule");
    }
};

void validate(std::span<const double> density) {
    if (!std::ranges::all_of(density, [](double x) { return std::isfinite(x); })) unsupported("non-finite density");
}
} // namespace

std::expected<gameplay::FlatLayers, std::string> surface_column(
    const contracts::VersionBundle& bundle, const auth::Json& rule,
    std::string_view fill, std::span<const double> density) {
    if (density.size() != static_cast<std::size_t>(bundle.world.height) || density.empty() || density.size() > max_height)
        return std::unexpected("wrong density column height");
    try {
        validate(density);
        Rules rules;
        Compiler(bundle, rules).compile(rule, fill);
        std::vector<std::string_view> blocks(density.size(), "minecraft:air");
        rules.visit(density, 0, {}, [&](std::size_t i, int id) { blocks[i] = rules.blocks[id - 1]; });
        gameplay::FlatLayers runs;
        for (auto block : blocks) {
            if (runs.empty() || runs.back().block != block) runs.push_back({std::string(block), 1});
            else ++runs.back().height;
        }
        if (!runs.empty() && runs.back().block == "minecraft:air") runs.pop_back();
        if (auto expanded = gameplay::expand_flat_layers(bundle, runs); !expanded) unsupported(expanded.error());
        return runs;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

struct SpatialSurface::Plan : Rules {};

std::expected<SpatialSurface, std::string> SpatialSurface::compile(
    const contracts::VersionBundle& bundle, const auth::Json& rule, std::string_view fill,
    std::int64_t seed, const Definitions& noises, std::span<const std::string> biomes) {
    try {
        auto plan = std::make_shared<Plan>();
        Compiler(bundle, *plan, seed, &noises, biomes).compile(rule, fill);
        return SpatialSurface{std::move(plan)};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

std::span<const std::string> SpatialSurface::materials() const noexcept { return plan_->blocks; }
bool SpatialSurface::uses_noise() const noexcept { return !plan_->noises.empty(); }

gameplay::Terrain::Cells SpatialSurface::paint(contracts::ChunkPos pos, std::span<const double> samples) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("surface column outside world bounds");
    if (samples.size() != 256 * static_cast<std::size_t>(plan_->shape.height))
        throw std::invalid_argument("wrong spatial density sample count");
    gameplay::Terrain::Cells result(samples.size());
    if (plan_->steps.empty()) {
        std::ranges::transform(samples, result.begin(), [](double value) {
            if (!std::isfinite(value)) unsupported("non-finite density");
            return value > 0.;
        });
        return result;
    }
    validate(samples);
    const auto origin = contracts::chunk_origin(pos);
    Signals signals{};
    for (int xz = 0; xz < 256; ++xz) {
        for (std::size_t i = 0; i < plan_->noises.size(); ++i)
            signals[i] = plan_->noises[i].sample(origin.x + xz % 16, 0, origin.z + xz / 16);
        plan_->visit(samples, xz, signals, [&](std::size_t i, int id) { result[i] = static_cast<std::uint8_t>(id); });
    }
    return result;
}

} // namespace circuit::server
