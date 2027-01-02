// SPDX-License-Identifier: AGPL-3.0-only
#include "surface_column.hpp"
#include "aquifer.hpp"
#include "biome_source.hpp"
#include "biome_zoom.hpp"
#include "density_json.hpp"
#include "registries.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/temperature.hpp>
#include <algorithm>
#include <limits>
#include <array>
#include <bitset>
#include <cmath>
#include <cstring>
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

// The level of no fluid above a cell.
constexpr int no_water = std::numeric_limits<int>::min();

// The two-dimensional noises of one chunk, each evaluated when a rule first
// asks for it: most of them belong to a few biomes.
class Signals {
public:
    Signals(std::span<const TerrainNoise> noises, contracts::BlockPos origin)
        : noises_(noises), origin_(origin), sheets_(noises.size()) {}
    [[nodiscard]] double at(int noise, int xz) const {
        auto& sheet = sheets_[static_cast<std::size_t>(noise)];
        if (!sheet) noises_[static_cast<std::size_t>(noise)].sheet(origin_.x, origin_.z, sheet.emplace());
        return (*sheet)[static_cast<std::size_t>(xz)];
    }

private:
    std::span<const TerrainNoise> noises_;
    contracts::BlockPos origin_;
    mutable std::vector<std::optional<std::array<double, 256>>> sheets_;
};

struct Rules;

// One solid cell. What few rules ask for is found on demand.
struct Depth {
    const Rules& rules;
    const struct Scene& scene;
    int xz;
    int y, floor;
    int water;
    int x, z;
    int surface;
    std::optional<int> preliminary;

    [[nodiscard]] double signal(int noise) const;
    [[nodiscard]] double secondary() const;
    [[nodiscard]] std::uint8_t biome() const;
    [[nodiscard]] bool steep() const;
    [[nodiscard]] bool cold() const;
    // Whether at most `limit` cells of this run lie at or below this one.
    [[nodiscard]] bool ceiling(int limit) const;
};

enum class Test { always, floor, ceiling, height, height_with_depth, water, water_with_depth, noise, gradient, biome, cold, steep, hole, preliminary, replace, clay };

struct Step {
    Test test{Test::always};
    int value{};
    bool invert{};
    std::size_t skip{};
    double low{}, high{};
    std::bitset<256> selected{};
    int multiplier{}, secondary_range{};

    int thickness(const Depth& d) const {
        return value + d.surface * multiplier + (secondary_range ? static_cast<int>(d.secondary() * secondary_range) : 0);
    }

    bool match(const Depth& d, std::span<const PositionalRandom> gradients) const {
        switch (test) {
        case Test::always: return true;
        case Test::steep: return d.steep();
        case Test::hole: return d.surface <= 0;
        case Test::preliminary: return d.preliminary && d.y >= *d.preliminary + d.surface - 8;
        case Test::floor: return d.floor <= thickness(d);
        case Test::ceiling: return d.ceiling(thickness(d));
        case Test::height: return d.y >= thickness(d);
        case Test::height_with_depth: return d.y + d.floor >= thickness(d);
        case Test::water: return d.water == no_water || d.y >= d.water + thickness(d);
        case Test::water_with_depth: return d.water == no_water || d.y + d.floor >= d.water + thickness(d);
        case Test::noise: {
            const double sample = d.signal(value);
            return sample >= low && sample <= high;
        }
        case Test::gradient:
            if (d.y <= low) return true;
            if (d.y >= high) return false;
            return gradients[value].sample(d.x, d.y, d.z) < (high - d.y) / (high - low);
        case Test::biome: return selected[d.biome()];
        case Test::cold: return d.cold();
        case Test::replace: case Test::clay: break;
        }
        throw std::logic_error("not a surface condition");
    }
};

// The broad mask and the thinner pillars use separate spatial scales.
// Sample these banks only for a column whose top biome can use them.
struct Spires {
    TerrainNoise mask, pillar, roof;
    std::bitset<256> enabled;

    double signal(int x, int z, double scale) const {
        return std::min(8.25 * std::abs(mask.sample(x, 0., z)), 15. * pillar.sample(x * scale, 0., z * scale));
    }

    std::optional<int> plateau(int x, int z) const {
        const double s = signal(x, z, .2);
        if (s <= 0.) return {};
        // On flat dry probes even a shifted sea leaves the base at Y=64.
        const double cap = 24. + std::ceil(75. * std::abs(roof.sample(x * .75, 0., z * .75)));
        return 64 + static_cast<int>(std::min(2.5 * s * s, cap));
    }

    double iceberg(int x, int z, float temperature) const {
        const double s = signal(x, z, 1.28);
        if (s <= 1.8) return 0.;
        const auto cap = 14. + std::ceil(60. * std::abs(roof.sample(x * 1.17, 0., z * 1.17)));
        return std::min(1.2 * s * s, cap) - (temperature > .1f ? 2. : 0.);
    }
};

// The column that the rules paint. `density` and `local` hold all levels of its
// stacks, 256 or a single one, bottom first.
struct Scene {
    contracts::BlockPos origin;
    std::span<const double> density;
    std::span<const AquiferCell> local;
    Signals signals;
    ZoomedBiomes* biomes{};
    std::bitset<256> steep{};
    std::array<int, 256> exposed{}, raised{}; // what a spire adds to a stack
    std::array<std::optional<int>, 256> preliminary{};
};

// The number of levels up to the highest one of a chunk column that is not
// all air.
int highest(std::span<const AquiferCell> cells) {
    static_assert(sizeof(AquiferCell) == 1 && static_cast<int>(AquiferCell::air) == 0);
    auto levels = cells.size() / 256;
    for (; levels; --levels) {
        std::array<std::uint64_t, 32> words;
        std::memcpy(words.data(), cells.data() + (levels - 1) * 256, sizeof words);
        if (std::ranges::any_of(words, [](auto word) { return word != 0; })) break;
    }
    return static_cast<int>(levels);
}

struct Rules {
    contracts::WorldShape shape;
    std::vector<std::string> blocks;
    std::vector<TerrainNoise> noises;
    std::vector<PositionalRandom> gradients;
    std::vector<Step> steps;
    std::optional<ClayBands> clay;
    std::optional<Spires> badlands, ocean;
    int ice{}, snow{};
    int primary{-1}, secondary{-1};
    std::optional<PositionalRandom> jitter;
    bool spatial_biomes{}, slopes{}, estimate{}, climate{};
    std::vector<float> temperatures;
    std::bitset<256> frozen;
    int sea{}, lava_top{}, upper_fluid{}, lower_fluid{};
    bool aquifer{};
    // By level: what every cell below the preliminary surface becomes, or -1
    // where that depends on more than the level.
    std::vector<int> deep;

    // The levels from here down need no more than the position below the
    // preliminary surface.
    int still{};

    void find_deep() {
        deep.assign(static_cast<std::size_t>(shape.height), -1);
        bool settled = true;
        for (int level = 0; level < shape.height; ++level) {
            const int y = shape.min_y + level;
            // Follow the steps as far as the level decides them. One that
            // depends on the position in its gradient goes both ways.
            std::vector<bool> reached(steps.size() + 1);
            reached[0] = true;
            std::vector<int> ends;
            bool positional = true;
            for (std::size_t i = 0; i <= steps.size(); ++i) {
                if (!reached[i]) continue;
                if (i == steps.size()) {
                    ends.push_back(1);
                    continue;
                }
                const auto& step = steps[i];
                const auto go = [&](bool match) { reached[match != step.invert ? i + 1 : static_cast<std::size_t>(step.skip)] = true; };
                if (step.test == Test::replace) ends.push_back(step.value);
                else if (step.test == Test::always) go(true);
                else if (step.test == Test::preliminary) go(false);
                else if (step.test != Test::gradient) positional = false;
                else {
                    if (y < step.high) go(true);
                    if (y > step.low) go(false);
                }
            }
            settled &= positional;
            if (settled) still = level + 1;
            if (positional && ends.size() == 1) deep[static_cast<std::size_t>(level)] = ends.front();
        }
    }

    void fluids(std::optional<SpatialSurface::Sea> settings) {
        sea = settings ? settings->level : shape.min_y;
        if (sea < shape.min_y || sea > shape.min_y + shape.height) unsupported("global fluid level");
        aquifer = settings && settings->local;
        if (!aquifer && sea == shape.min_y) return;
        // The lower lava layer exists only under the global sea. A lava
        // preset has a single region up to the selected surface.
        lava_top = settings->lava ? sea : std::min(sea, -54);
        auto reserve = [&](std::string_view key) {
            // A surface rule can already have reserved a fluid source.
            const auto existing = std::ranges::find(blocks, key);
            if (existing != blocks.end()) return static_cast<int>(existing - blocks.begin()) + 1;
            if (blocks.size() >= 255) unsupported("fluid palette size");
            blocks.emplace_back(key);
            return static_cast<int>(blocks.size());
        };
        if (aquifer || lava_top > shape.min_y) lower_fluid = reserve("minecraft:lava");
        if (aquifer || sea > lava_top) upper_fluid = reserve("minecraft:water");
    }

    int choose(const Depth& d) const {
        for (std::size_t i = 0; i < steps.size();) {
            const auto& step = steps[i];
            if (step.test == Test::replace) return step.value;
            if (step.test == Test::clay) return clay->at(d.y, d.signal(step.value));
            i = step.match(d, gradients) != step.invert ? i + 1 : step.skip;
        }
        return 1; // The original fill material.
    }

    int thickness(const Scene& scene, int xz) const {
        // Convert toward zero, including in deep negative excursions.
        return primary < 0 ? 0 : static_cast<int>(scene.signals.at(primary, xz) * 2.75 + 3. +
                                                  jitter->column(scene.origin.x + xz % 16, scene.origin.z + xz / 16) * .25);
    }

    void freeze(gameplay::Terrain::Cells& result, int xz, int x, int z, int floor, float base) const {
        const auto rise = ocean->iceberg(x, z, base);
        if (rise <= 2.) return;
        const int surface = sea + static_cast<int>(rise);
        const int bottom = static_cast<int>(std::floor(sea - rise - 7.));
        auto random = jitter->sequence(x, 0, z);
        int remaining = 3 + random.next_int(4);
        const int snow_line = sea + 19 + random.next_int(10);
        const int end = std::max({shape.min_y, floor, bottom + 1});
        const int start = std::min(shape.min_y + shape.height, surface);
        // Only an eligible air or water cell advances the position stream.
        for (int y = start - 1; y >= end; --y) {
            auto& id = result[(y - shape.min_y) * 256 + xz];
            if (!id) {
                if (random.next_double() <= .01) continue;
            } else if (id != upper_fluid || y >= sea || random.next_double() <= .15) continue;
            if (y >= snow_line && remaining) {
                id = static_cast<std::uint8_t>(snow);
                --remaining;
            } else id = static_cast<std::uint8_t>(ice);
        }
    }

    [[nodiscard]] bool solid(const Scene& scene, int level, int xz) const {
        const auto at = static_cast<std::size_t>(xz);
        if (level >= scene.exposed[at] && level < scene.raised[at]) return true;
        const auto index = static_cast<std::size_t>(level) * (scene.density.size() / static_cast<std::size_t>(shape.height)) + at;
        return scene.local.empty() ? scene.density[index] > 0. : scene.local[index] == AquiferCell::solid;
    }

    // Measure uninterrupted solid runs after raising any exposed spire.
    // Pass the vertical profile or a complete column.
    template<class Emit>
    void visit(const Scene& scene, Emit emit) const {
        const auto stacks = static_cast<int>(scene.density.size() / static_cast<std::size_t>(shape.height));
        struct Stack {
            int above{}, water{no_water}, surface{}, limit{std::numeric_limits<int>::max()};
        };
        std::array<Stack, 256> state;
        int top{}, limit = std::numeric_limits<int>::max();
        for (int xz = 0; xz < stacks; ++xz) {
            auto& stack = state[static_cast<std::size_t>(xz)];
            stack.surface = thickness(scene, xz);
            if (const auto height = scene.preliminary[static_cast<std::size_t>(xz)]) stack.limit = *height + stack.surface - 8;
            top = std::max(top, scene.raised[static_cast<std::size_t>(xz)]);
            limit = std::min(limit, stack.limit);
        }
        // Below this the stacks need not be followed any more.
        const int quiet = scene.local.empty() || top ? 0
                          : limit == std::numeric_limits<int>::max() ? still : std::min(still, limit - shape.min_y);
        // Air clears the water line and the depth from above. Fluid
        // occupies a cavity without counting as another stone block.
        for (int level = (stacks == 256 && !scene.local.empty() ? std::max(top, highest(scene.local)) : shape.height) - 1; level >= 0; --level) {
            const int y = shape.min_y + level;
            const auto first = static_cast<std::size_t>(level) * static_cast<std::size_t>(stacks);
            const auto layer = scene.local.empty() ? scene.local : scene.local.subspan(first, static_cast<std::size_t>(stacks));
            const auto open = y >= sea ? AquiferCell::air : y < lava_top ? AquiferCell::lava : AquiferCell::water;
            const int common = deep[static_cast<std::size_t>(level)];
            if (level < quiet && common >= 0) {
                for (std::size_t at = 0; at < layer.size(); ++at)
                    emit(first + at, (layer[at] == AquiferCell::solid) * common | (layer[at] == AquiferCell::water) * upper_fluid |
                                     (layer[at] == AquiferCell::lava) * lower_fluid);
                continue;
            }
            for (int xz = 0; xz < stacks; ++xz) {
                const auto at = static_cast<std::size_t>(xz);
                auto& stack = state[at];
                const bool spire = level < top && level >= scene.exposed[at] && level < scene.raised[at];
                const auto material = spire ? AquiferCell::solid : !layer.empty() ? layer[at]
                                      : scene.density[first + at] > 0. ? AquiferCell::solid : open;
                if (material == AquiferCell::air) {
                    stack.above = 0;
                    stack.water = no_water;
                    continue;
                }
                if (material != AquiferCell::solid) {
                    if (stack.water == no_water) stack.water = y + 1;
                    emit(first + at, material == AquiferCell::lava ? lower_fluid : upper_fluid);
                    continue;
                }
                ++stack.above;
                if (common >= 0 && y < stack.limit) {
                    emit(first + at, common);
                    continue;
                }
                emit(first + at, choose({*this, scene, xz, y, stack.above, stack.water, scene.origin.x + xz % 16,
                                         scene.origin.z + xz / 16, stack.surface, scene.preliminary[at]}));
            }
        }
    }
};

double Depth::signal(int noise) const { return scene.signals.at(noise, xz); }
double Depth::secondary() const { return rules.secondary < 0 ? 0. : (signal(rules.secondary) + 1.) * .5; }
std::uint8_t Depth::biome() const { return scene.biomes ? scene.biomes->at(xz % 16, y, xz / 16) : std::uint8_t{}; }
bool Depth::steep() const { return scene.steep[static_cast<std::size_t>(xz)]; }
bool Depth::cold() const {
    if (!rules.climate) return false;
    const auto slot = biome();
    const bool patch = rules.frozen[slot] && gameplay::temperature::ocean_patch(x, z);
    return gameplay::temperature::cold(patch ? .2f : rules.temperatures[slot], rules.sea, y,
                                       gameplay::temperature::offset(x, z));
}
bool Depth::ceiling(int limit) const {
    const int level = y - rules.shape.min_y;
    if (limit < 1) return false;
    for (int i = 1; i <= limit; ++i) if (level < i || !rules.solid(scene, level - i, xz)) return true;
    return false;
}

class Compiler {
public:
    Compiler(const contracts::VersionBundle& bundle, Rules& out,
             std::int64_t seed = 0, const SpatialSurface::Definitions* noises = nullptr,
             std::span<const std::string> biomes = {}, NoiseRandom mode = NoiseRandom::modern)
        : bundle_(bundle), out_(out), seed_(seed), random_(mode), definitions_(noises), biomes_(biomes) {}

    void compile(const Json& root, std::string_view fill, std::optional<contracts::WorldShape> builtin_shape = {}) {
        builtin_ = builtin_shape.has_value();
        // For a short Nether profile, the top anchor belongs to the
        // noise field. The dimension still has its full build height.
        anchors_ = builtin_shape.value_or(bundle_.world);
        if (anchors_.min_y != bundle_.world.min_y || anchors_.height <= 0 || anchors_.height > bundle_.world.height)
            unsupported("surface anchor range");
        out_.shape = bundle_.world;
        out_.sea = out_.shape.min_y;
        if (out_.shape.height <= 0 || static_cast<std::size_t>(out_.shape.height) > max_height)
            unsupported("surface height");
        material(fill);
        rule(root, 0);
        if (definitions_ && !biomes_.empty()) {
            out_.badlands = spires("minecraft:badlands", "minecraft:eroded_badlands");
            out_.ocean = spires("minecraft:iceberg", "minecraft:frozen_ocean", "minecraft:deep_frozen_ocean");
            if (out_.badlands || out_.ocean) {
                out_.spatial_biomes = true;
                out_.estimate = true;
            }
            if (out_.ocean) {
                need_thickness();
                out_.ice = material("minecraft:packed_ice");
                out_.snow = material("minecraft:snow_block");
            }
        }
        if (definitions_ && out_.steps.size() > (builtin_ ? 512u : 128u))
            unsupported("spatial surface budget");
    }

private:
    const contracts::VersionBundle& bundle_;
    Rules& out_;
    std::int64_t seed_;
    NoiseRandom random_;
    const SpatialSurface::Definitions* definitions_;
    std::span<const std::string> biomes_;
    std::map<std::string, int> named_;
    std::size_t budget_ = 1024;
    bool builtin_{};
    contracts::WorldShape anchors_{};

    int material(std::string_view id) {
        if (builtin_ && id == "minecraft:air") return 0;
        if (id.size() > 64 || !id.starts_with("minecraft:") || id == "minecraft:air") unsupported("surface block");
        const auto existing = std::ranges::find(out_.blocks, id);
        if (existing != out_.blocks.end()) return static_cast<int>(existing - out_.blocks.begin()) + 1;
        const gameplay::FlatLayer test{std::string(id), 1};
        // A spatial surface may hold falling sediment, like a built-in one.
        const bool sediment = definitions_ &&
            (id == "minecraft:sand" || id == "minecraft:red_sand" || id == "minecraft:gravel");
        if (!builtin_ && !sediment && !gameplay::expand_flat_layers(bundle_, {&test, 1})) unsupported(id);
        if (out_.blocks.size() >= 255) unsupported("surface material count");
        out_.blocks.emplace_back(id);
        return static_cast<int>(out_.blocks.size());
    }

    void need_thickness() {
        if (out_.primary >= 0) return;
        out_.primary = noise("minecraft:surface");
        out_.jitter.emplace(seed_, random_);
    }

    Step with_depth(Step step, int multiplier, int secondary = 0) {
        if (multiplier) need_thickness();
        if (secondary && out_.secondary < 0) out_.secondary = noise("minecraft:surface_secondary");
        step.multiplier = multiplier;
        step.secondary_range = secondary;
        return step;
    }

    TerrainNoise bank(const std::string& key) {
        if (!definitions_) unsupported("noise on a shared profile");
        const auto found = definitions_->find(key);
        if (found == definitions_->end() || found->second.size() > 256 * 1024)
            unsupported("surface noise");
        const auto input = Json::parse(found->second);
        if (!input) unsupported("invalid surface noise");
        auto bank = TerrainNoise::compile(seed_, key, *input, random_);
        if (!bank) unsupported(bank.error());
        return std::move(*bank);
    }

    std::optional<Spires> spires(const std::string& key, std::string_view first, std::string_view second = {}) {
        std::bitset<256> enabled;
        for (std::size_t i = 0; i < biomes_.size(); ++i)
            if (biomes_[i] == first || biomes_[i] == second) enabled.set(i);
        if (enabled.none()) return {};
        return Spires{bank(key + "_surface"), bank(key + "_pillar"), bank(key + "_pillar_roof"), enabled};
    }

    int noise(const std::string& key) {
        if (auto seen = named_.find(key); seen != named_.end()) return seen->second;
        if (out_.noises.size() == max_noises) unsupported("surface noise");
        const auto index = static_cast<int>(out_.noises.size());
        out_.noises.emplace_back(bank(key));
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
            return with_depth({include ? Test::height_with_depth : Test::height, anchor(test, "anchor", anchors_)},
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
            step.low = anchor(test, "true_at_and_below", anchors_);
            step.high = anchor(test, "false_at_and_above", anchors_);
            if (step.low >= step.high) unsupported("empty surface gradient");
            out_.gradients.emplace_back(seed_, text(test, "random_name"), random_);
            return step;
        }
        if (name == "minecraft:noise_threshold") {
            fields(test, 4);
            Step step{Test::noise, noise(text(test, "noise"))};
            // A named surface can leave one side open by using the
            // finite limit. These bounds are only compared, never scaled.
            const double limit = builtin_ ? std::numeric_limits<double>::max() : 1e6;
            step.low = number(test, "min_threshold", -limit, limit);
            step.high = number(test, "max_threshold", -limit, limit);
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
            const auto check = condition(field(node, "if_true"), depth + 1);
            // Only prune unreachable rules in the verified server pack.
            // External rules still undergo exhaustive validation.
            if (builtin_ && check.test == Test::always) {
                if (!check.invert) rule(field(node, "then_run"), depth + 1);
                return;
            }
            out_.steps.push_back(check);
            rule(field(node, "then_run"), depth + 1);
            out_.steps[index].skip = out_.steps.size();
        } else if (name == "minecraft:bandlands") {
            fields(node, 1);
            if (!definitions_ || random_ != NoiseRandom::modern) unsupported("clay bands require a modern noise field");
            const auto index = noise("minecraft:clay_bands_offset");
            if (!out_.clay) {
                std::array<std::uint8_t, ClayBands::materials.size()> codes{};
                for (std::size_t i = 0; i < codes.size(); ++i)
                    codes[i] = static_cast<std::uint8_t>(material(ClayBands::materials[i]));
                out_.clay.emplace(seed_);
                for (auto& layer : out_.clay->layers) layer = codes[layer];
            }
            out_.steps.push_back({Test::clay, index});
        } else if (name == "minecraft:block") {
            fields(node, 2);
            const auto& state = field(node, "result_state");
            const auto& id = text(state, "Name");
            if (builtin_ && state.find("Properties")) {
                fields(state, 2);
                const auto& props = object(state, "Properties", 1);
                if (id == "minecraft:deepslate" || id == "minecraft:basalt") expect(props, "axis", "y");
                else if (id == "minecraft:lava" || id == "minecraft:water") expect(props, "level", "0");
                else if (id == "minecraft:grass_block" || id == "minecraft:podzol" || id == "minecraft:mycelium")
                    expect(props, "snowy", "false");
                else unsupported("surface state properties");
            } else fields(state, 1);
            out_.steps.push_back({Test::replace, material(id)});
        } else unsupported("surface rule");
    }
};

void validate(std::span<const double> density) {
    if (!finite(density)) unsupported("non-finite density");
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
        rules.find_deep();
        rules.visit({{}, density, {}, Signals({}, {})}, [&](std::size_t i, int id) { blocks[i] = rules.blocks[id - 1]; });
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
    std::span<const float> temperatures, NoiseRandom mode,
    std::optional<contracts::WorldShape> builtin_shape, std::bitset<256> frozen) {
    try {
        auto plan = std::make_shared<Plan>();
        if (biomes && (!biomes->field || !biomes->field->matches(bundle, seed))) unsupported("surface biome identity");
        const auto names = biomes ? biomes->field->palette() : std::span<const std::string>{};
        Compiler(bundle, *plan, seed, &noises, names, mode).compile(rule, fill, builtin_shape);
        plan->fluids(sea);
        if (plan->climate || plan->ocean) {
            if (!sea || temperatures.size() != (names.empty() ? 1 : names.size()) ||
                !std::ranges::all_of(temperatures, [](float t) { return std::isfinite(t); }))
                unsupported("surface temperature palette");
            plan->temperatures.assign(temperatures.begin(), temperatures.end());
            plan->frozen = frozen;
            if (temperatures.size() > 1) plan->spatial_biomes = true;
        }
        if (plan->spatial_biomes) {
            if (!biomes || !biomes->window) unsupported("missing biome window");
            plan->window = biomes->window;
            plan->hashed_seed = hashed_world_seed(seed);
            plan->palette_size = names.size();
        }
        plan->find_deep();
        return SpatialSurface{std::move(plan)};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

std::span<const std::string> SpatialSurface::materials() const noexcept { return plan_->blocks; }
bool SpatialSurface::uses_noise() const noexcept { return plan_->badlands || plan_->climate || !plan_->noises.empty() || !plan_->gradients.empty(); }

bool SpatialSurface::needs_preliminary_surface() const noexcept { return plan_->estimate; }

std::array<int, 256> density_heights(contracts::WorldShape shape, int sea_level,
    std::span<const double> samples, std::span<const AquiferCell> local) {
    const auto sea = sea_level - shape.min_y;
    if (shape.height <= 0 || sea < 0 || sea > shape.height ||
        samples.size() != 256 * static_cast<std::size_t>(shape.height) ||
        (!local.empty() && local.size() != samples.size()))
        throw std::invalid_argument("invalid density column for the world surface");
    std::array<int, 256> top{};
    int level = local.empty() ? shape.height : highest(local);
    for (int missing = 256; missing && level > (local.empty() ? sea : 0); --level)
        for (std::size_t i = 0; i < 256; ++i) {
            const auto at = static_cast<std::size_t>(level - 1) * 256 + i;
            if (top[i] || (local.empty() ? samples[at] <= 0. : local[at] == AquiferCell::air)) continue;
            top[i] = level;
            --missing;
        }
    if (local.empty()) for (auto& y : top) y = std::max(y, sea);
    return top;
}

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
    if (local.empty() && !plan_->badlands && !plan_->ocean && plan_->steps.empty() && plan_->sea == plan_->shape.min_y) {
        std::ranges::transform(samples, result.begin(), [](double value) {
            if (!std::isfinite(value)) unsupported("non-finite density");
            return value > 0.;
        });
        return result;
    }
    validate(samples);
    std::optional<ZoomedBiomes> biomes;
    std::bitset<256> present{1};
    if (plan_->window) {
        auto cells = plan_->window(pos);
        present.reset();
        for (const auto id : cells) present.set(id);
        if ((present >> plan_->palette_size).any()) throw std::invalid_argument("surface biome outside local palette");
        biomes.emplace(pos, plan_->shape, plan_->hashed_seed, std::move(cells));
    }
    const bool badlands = plan_->badlands && (plan_->badlands->enabled & present).any();
    const bool ocean = plan_->ocean && (plan_->ocean->enabled & present).any();
    // The steepness test reads the original surface, including water.
    // Clamp each neighbour independently to this chunk. Reading the
    // loaded world here would make a border depend on exploration order.
    const auto origin = contracts::chunk_origin(pos);
    Scene scene{origin, samples, local, Signals(plan_->noises, origin), biomes ? &*biomes : nullptr};
    std::array<int, 256> top{};
    if (plan_->slopes || badlands || ocean)
        top = density_heights(plan_->shape, plan_->sea, samples, local);
    if (plan_->slopes) {
        for (int i = 0; i < 256; ++i) {
            const auto north = top[i < 16 ? i : i - 16];
            const auto south = top[i >= 240 ? i : i + 16];
            const auto west = top[i % 16 ? i - 1 : i];
            const auto east = top[i % 16 == 15 ? i : i + 1];
            scene.steep.set(i, south - north >= 4 || west - east >= 4);
        }
    }
    const auto slot = [&](int xz) {
        return biomes ? biomes->at(xz % 16, plan_->shape.min_y + std::min(top[static_cast<std::size_t>(xz)], plan_->shape.height - 1), xz / 16)
                      : std::uint8_t{};
    };
    for (int xz = 0; xz < 256; ++xz) {
        const auto at = static_cast<std::size_t>(xz);
        if (corners) scene.preliminary[at] = interpolate(*corners, xz % 16, xz / 16);
        const int exposed = top[at];
        if (!badlands || !exposed || !plan_->solid(scene, exposed - 1, xz) || !plan_->badlands->enabled[slot(xz)]) continue;
        if (const auto peak = plan_->badlands->plateau(origin.x + xz % 16, origin.z + xz / 16)) {
            scene.exposed[at] = exposed;
            // A pack can raise it above the world.
            scene.raised[at] = std::min(*peak - plan_->shape.min_y + 1, plan_->shape.height);
        }
    }
    plan_->visit(scene, [&](std::size_t i, int id) { result[i] = static_cast<std::uint8_t>(id); });
    for (int xz = 0; ocean && xz < 256; ++xz) {
        const auto height = scene.preliminary[static_cast<std::size_t>(xz)];
        const auto biome = height ? slot(xz) : std::uint8_t{};
        if (!height || !plan_->ocean->enabled[biome]) continue;
        const int x = origin.x + xz % 16, z = origin.z + xz / 16;
        const bool patch = plan_->frozen[biome] && gameplay::temperature::ocean_patch(x, z);
        plan_->freeze(result, xz, x, z, *height + plan_->thickness(scene, xz) - 8, patch ? .2f : plan_->temperatures[biome]);
    }
    return result;
}

} // namespace circuit::server
