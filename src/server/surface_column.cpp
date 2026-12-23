// SPDX-License-Identifier: AGPL-3.0-only
#include "surface_column.hpp"
#include "aquifer.hpp"
#include "biome_source.hpp"
#include "biome_zoom.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include "terrain_noise.hpp"
#include "temperature.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace density_json;
constexpr std::size_t max_height = 4096, max_noises = 16;

std::optional<int> interpolate(const PreliminarySurface& corners, int x, int z) {
    // A missing crossing contributes no height along an edge where
    // its weight is zero. Everywhere else the condition must fail.
    const std::array weight{(16 - x) * (16 - z), x * (16 - z), (16 - x) * z, x * z};
    int sum = 0;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        if (!weight[i]) continue;
        if (!corners[i]) return std::nullopt;
        sum += *corners[i] * weight[i];
    }
    return sum >> 8; // Divide by 16 squared, rounding negative heights down.
}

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
    std::optional<int> water;
    std::uint8_t biome;
    int x, z;
    int surface;
    double secondary;
    bool steep, cold;
    std::optional<int> preliminary;
};

using Signals = std::array<double, max_noises>;
enum class Test { always, floor, ceiling, height, height_with_depth, water, water_with_depth, noise, gradient, biome, cold, steep, hole, preliminary, replace };

struct Step {
    Test test{Test::always};
    int value{};
    bool invert{};
    std::size_t skip{};
    double low{}, high{};
    std::bitset<256> selected{};
    int multiplier{}, secondary_range{};

    int thickness(const Depth& d) const noexcept {
        return value + d.surface * multiplier + static_cast<int>(d.secondary * secondary_range);
    }

    bool match(const Depth& d, const Signals& samples, std::span<const PositionalRandom> gradients) const {
        switch (test) {
        case Test::always: return true;
        case Test::steep: return d.steep;
        case Test::hole: return d.surface <= 0;
        case Test::preliminary: return d.preliminary && d.y >= *d.preliminary + d.surface - 8;
        case Test::floor: return d.floor <= thickness(d);
        case Test::ceiling: return d.ceiling <= thickness(d);
        case Test::height: return d.y >= thickness(d);
        case Test::height_with_depth: return d.y + d.floor >= thickness(d);
        case Test::water: return !d.water || d.y >= *d.water + thickness(d);
        case Test::water_with_depth: return !d.water || d.y + d.floor >= *d.water + thickness(d);
        case Test::noise: return samples[value] >= low && samples[value] <= high;
        case Test::gradient:
            if (d.y <= low) return true;
            if (d.y >= high) return false;
            return gradients[value].sample(d.x, d.y, d.z) < (high - d.y) / (high - low);
        case Test::biome: return selected[d.biome];
        case Test::cold: return d.cold;
        case Test::replace: break;
        }
        throw std::logic_error("not a surface condition");
    }
};

struct Rules {
    contracts::WorldShape shape;
    std::vector<std::string> blocks;
    std::vector<TerrainNoise> noises;
    std::vector<PositionalRandom> gradients;
    std::vector<Step> steps;
    int primary{-1}, secondary{-1};
    std::optional<PositionalRandom> jitter;
    bool spatial_biomes{}, slopes{}, estimate{}, climate{};
    std::vector<float> temperatures;
    int sea{}, lava_top{}, upper_fluid{}, lower_fluid{};
    bool aquifer{};

    void fluids(std::optional<SpatialSurface::Sea> settings) {
        sea = settings ? settings->level : shape.min_y;
        if (sea < shape.min_y || sea > shape.min_y + shape.height) unsupported("global fluid level");
        aquifer = settings && settings->local;
        if (!aquifer && sea == shape.min_y) return;
        // The lower lava layer exists only under the global sea. A lava
        // preset has a single region up to the selected surface.
        lava_top = settings->lava ? sea : std::min(sea, -54);
        auto reserve = [&](std::string_view key) {
            if (blocks.size() >= 255) unsupported("fluid palette size");
            blocks.emplace_back(key);
            return static_cast<int>(blocks.size());
        };
        if (aquifer || lava_top > shape.min_y) lower_fluid = reserve("minecraft:lava");
        if (aquifer || sea > lava_top) upper_fluid = reserve("minecraft:water");
    }

    int choose(const Depth& d, const Signals& signals) const {
        for (std::size_t i = 0; i < steps.size();) {
            const auto& step = steps[i];
            if (step.test == Test::replace) return step.value;
            i = step.match(d, signals, gradients) != step.invert ? i + 1 : step.skip;
        }
        return 1; // The original fill material.
    }

    // Measure every uninterrupted solid run from the unmodified input.
    // Pass the vertical profile or one X,Z stack of a complete column.
    template<class Emit>
    void visit(std::span<const double> density, int xz, const Signals& signals, Emit emit,
               std::span<const std::uint8_t> biomes = {}, contracts::BlockPos origin = {}, bool steep = false,
               std::optional<int> preliminary = {}, std::span<const AquiferCell> local = {}) const {
        const auto stride = density.size() / static_cast<std::size_t>(shape.height);
        auto solid = [&](int y) {
            const auto index = y * stride + xz;
            return local.empty() ? density[index] > 0. : local[index] == AquiferCell::solid;
        };
        // Air clears the water line and the depth from above. Fluid
        // occupies a cavity without counting as another stone block.
        const int x = origin.x + xz % 16, z = origin.z + xz / 16;
        // Convert toward zero, including in deep negative excursions.
        const auto surface = primary < 0 ? 0 :
            static_cast<int>(signals[primary] * 2.75 + 3. + jitter->column(x, z) * .25);
        const auto offset = climate ? temperature::offset(x, z) : 0.f;
        const auto extra = secondary < 0 ? 0. : (signals[secondary] + 1.) * .5;
        int top = shape.height;
        int above = 0;
        std::optional<int> water;
        while (top > 0) {
            if (!solid(top - 1)) {
                --top;
                const auto y = shape.min_y + top;
                const auto index = top * stride + xz;
                const auto material = !local.empty() ? local[index] :
                    y >= sea ? AquiferCell::air : y < lava_top ? AquiferCell::lava : AquiferCell::water;
                if (material != AquiferCell::air) {
                    if (!water) water = y + 1;
                    emit(index, material == AquiferCell::lava ? lower_fluid : upper_fluid);
                } else {
                    above = 0;
                    water.reset();
                }
                continue;
            }
            int bottom = top - 1;
            while (bottom && solid(bottom - 1)) --bottom;
            while (top > bottom) {
                --top;
                const auto index = top * stride + xz;
                const auto slot = biomes.empty() ? std::uint8_t{} : biomes[index];
                const int y = shape.min_y + top;
                const bool cold = climate && temperature::cold(temperatures[slot], sea, y, offset);
                emit(index, choose({y, ++above, top - bottom + 1, water, slot,
                                    x, z, surface, extra, steep, cold, preliminary}, signals));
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
        out_.sea = out_.shape.min_y;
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

    void need_thickness() {
        if (out_.primary >= 0) return;
        out_.primary = noise("minecraft:surface");
        out_.jitter.emplace(seed_);
    }

    Step with_depth(Step step, int multiplier, int secondary = 0) {
        if (multiplier) need_thickness();
        if (secondary && out_.secondary < 0) out_.secondary = noise("minecraft:surface_secondary");
        step.multiplier = multiplier;
        step.secondary_range = secondary;
        return step;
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
            if (std::ranges::all_of(biomes_, [&](const auto& id) { return selected(id) == match; }))
                return {Test::always, 0, !match};
            Step step{Test::biome};
            for (std::size_t i = 0; i < biomes_.size(); ++i) step.selected.set(i, selected(biomes_[i]));
            out_.spatial_biomes = true;
            return step;
        }
        if (name == "minecraft:temperature") {
            fields(test, 1);
            if (!definitions_) unsupported("temperature on a shared profile");
            out_.climate = true;
            return {Test::cold};
        }
        if (name == "minecraft:above_preliminary_surface") {
            fields(test, 1);
            need_thickness();
            out_.estimate = true;
            return {Test::preliminary};
        }
        if (name == "minecraft:hole") {
            fields(test, 1);
            need_thickness();
            return {Test::hole};
        }
        if (name == "minecraft:steep") {
            fields(test, 1);
            if (!definitions_) unsupported("steepness on a shared profile");
            out_.slopes = true;
            return {Test::steep};
        }
        if (name == "minecraft:stone_depth") {
            fields(test, 5);
            const auto& side = text(test, "surface_type");
            if (side != "floor" && side != "ceiling") unsupported("surface type");
            const Step step{side == "floor" ? Test::floor : Test::ceiling, 1 + integer(test, "offset", -4096, 4096)};
            return with_depth(step, boolean(test, "add_surface_depth") ? 1 : 0,
                              integer(test, "secondary_depth_range", -4096, 4096));
        }
        if (name == "minecraft:y_above") {
            fields(test, 4);
            const int multiplier = integer(test, "surface_depth_multiplier", -20, 20);
            const bool include = boolean(test, "add_stone_depth");
            return with_depth({include ? Test::height_with_depth : Test::height, anchor(test, "anchor", bundle_.world)},
                              multiplier);
        }
        if (name == "minecraft:water") {
            fields(test, 4);
            const int multiplier = integer(test, "surface_depth_multiplier", -20, 20);
            const int offset = integer(test, "offset", -4096, 4096);
            const bool depth = boolean(test, "add_stone_depth");
            return with_depth({depth ? Test::water_with_depth : Test::water, offset}, multiplier);
        }
        if (name == "minecraft:vertical_gradient") {
            fields(test, 4);
            if (!definitions_) unsupported("random transition on a shared profile");
            Step step{Test::gradient, static_cast<int>(out_.gradients.size())};
            step.low = anchor(test, "true_at_and_below", bundle_.world);
            step.high = anchor(test, "false_at_and_above", bundle_.world);
            if (step.low >= step.high) unsupported("empty surface gradient");
            out_.gradients.emplace_back(seed_, text(test, "random_name"));
            return step;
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

struct SpatialSurface::Plan : Rules {
    gameplay::BiomeField::Sample window;
    std::int64_t hashed_seed{};
    std::size_t palette_size{};
};

std::expected<SpatialSurface, std::string> SpatialSurface::compile(
    const contracts::VersionBundle& bundle, const auth::Json& rule, std::string_view fill,
    std::int64_t seed, const Definitions& noises, const BiomeMap* biomes, std::optional<Sea> sea,
    std::span<const float> temperatures) {
    try {
        auto plan = std::make_shared<Plan>();
        if (biomes && (!biomes->field || !biomes->field->matches(bundle, seed))) unsupported("surface biome identity");
        const auto names = biomes ? biomes->field->palette() : std::span<const std::string>{};
        Compiler(bundle, *plan, seed, &noises, names).compile(rule, fill);
        plan->fluids(sea);
        if (plan->climate) {
            if (!sea || temperatures.size() != (names.empty() ? 1 : names.size()) ||
                !std::ranges::all_of(temperatures, [](float t) { return std::isfinite(t); }))
                unsupported("surface temperature palette");
            plan->temperatures.assign(temperatures.begin(), temperatures.end());
            if (temperatures.size() > 1) plan->spatial_biomes = true;
        }
        if (plan->spatial_biomes) {
            if (!biomes || !biomes->window) unsupported("missing biome window");
            plan->window = biomes->window;
            plan->hashed_seed = hashed_world_seed(seed);
            plan->palette_size = names.size();
        }
        return SpatialSurface{std::move(plan)};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

std::span<const std::string> SpatialSurface::materials() const noexcept { return plan_->blocks; }
bool SpatialSurface::uses_noise() const noexcept { return plan_->climate || !plan_->noises.empty() || !plan_->gradients.empty(); }

bool SpatialSurface::needs_preliminary_surface() const noexcept { return plan_->estimate; }

gameplay::Terrain::Cells SpatialSurface::paint(contracts::ChunkPos pos, std::span<const double> samples,
                                               std::optional<PreliminarySurface> corners,
                                               std::span<const AquiferCell> local) const {
    if (plan_->aquifer ? local.size() != samples.size() : !local.empty())
        throw std::invalid_argument("local fluid input mismatch");
    if (corners.has_value() != plan_->estimate ||
        (corners && std::ranges::any_of(*corners, [&](std::optional<int> y) {
             return y && (*y < plan_->shape.min_y || *y > plan_->shape.min_y + plan_->shape.height);
         })))
        throw std::invalid_argument("preliminary surface input mismatch");
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("surface column outside world bounds");
    if (samples.size() != 256 * static_cast<std::size_t>(plan_->shape.height))
        throw std::invalid_argument("wrong spatial density sample count");
    gameplay::Terrain::Cells result(samples.size());
    if (local.empty() && plan_->steps.empty() && plan_->sea == plan_->shape.min_y) {
        std::ranges::transform(samples, result.begin(), [](double value) {
            if (!std::isfinite(value)) unsupported("non-finite density");
            return value > 0.;
        });
        return result;
    }
    validate(samples);
    std::vector<std::uint8_t> biomes;
    if (plan_->window) {
        const auto cells = plan_->window(pos);
        if (std::ranges::any_of(cells, [&](auto id) { return id >= plan_->palette_size; }))
            throw std::invalid_argument("surface biome outside local palette");
        biomes = block_biomes(pos, plan_->shape, plan_->hashed_seed, cells);
    }
    // The steepness test reads the original surface, including water.
    // Clamp each neighbour independently to this chunk. Reading the
    // loaded world here would make a border depend on exploration order.
    std::bitset<256> steep;
    if (plan_->slopes) {
        std::array<int, 256> top{};
        const int sea = plan_->sea - plan_->shape.min_y;
        for (int i = 0; i < 256; ++i) {
            int y = plan_->shape.height;
            if (local.empty()) {
                while (y > sea && samples[(y - 1) * 256 + i] <= 0.) --y;
            } else {
                while (y > 0 && local[(y - 1) * 256 + i] == AquiferCell::air) --y;
            }
            top[i] = y;
        }
        for (int i = 0; i < 256; ++i) {
            const auto north = top[i < 16 ? i : i - 16];
            const auto south = top[i >= 240 ? i : i + 16];
            const auto west = top[i % 16 ? i - 1 : i];
            const auto east = top[i % 16 == 15 ? i : i + 1];
            steep.set(i, south - north >= 4 || west - east >= 4);
        }
    }
    const auto origin = contracts::chunk_origin(pos);
    Signals signals{};
    for (int xz = 0; xz < 256; ++xz) {
        for (std::size_t i = 0; i < plan_->noises.size(); ++i)
            signals[i] = plan_->noises[i].sample(origin.x + xz % 16, 0, origin.z + xz / 16);
        const auto height = corners ? interpolate(*corners, xz % 16, xz / 16) : std::nullopt;
        plan_->visit(samples, xz, signals, [&](std::size_t i, int id) { result[i] = static_cast<std::uint8_t>(id); },
                     biomes, origin, steep[xz], height, local);
    }
    return result;
}

} // namespace circuit::server
