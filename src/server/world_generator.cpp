// SPDX-License-Identifier: AGPL-3.0-only
#include "world_generator.hpp"
#include "feature_program.hpp"
#include "structure_program.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <map>
#include <mutex>

namespace circuit::server {
namespace {
using namespace contracts;
using gameplay::GeneratedPlacement;
using gameplay::GenerationError;
using gameplay::Terrain;
using enum gameplay::GenerationFailure;
namespace registry = gameplay::registry;

struct Unloaded {};

// Live columns as an immutable terrain that a structure can be painted on.
struct Canvas {
    std::map<ChunkPos, Terrain::Cells> columns;
    std::vector<gameplay::BlockState> palette;

    Canvas(const Terrain& base, std::string_view release, const gameplay::StructureBox& box, const gameplay::GenerationWindow& window)
        : palette(base.palette().begin(), base.palette().end()) {
        const auto shape = base.shape();
        const auto low = chunk_of(box.low), high = chunk_of(box.high);
        for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z)
            if (!window.loaded({x, z})) throw Unloaded{};
        // A tile entity has no place in a palette without contents. Any solid
        // block that no structure writes stands in for it.
        const auto stand_in = gameplay::BlockState::registered(
            registry::state_of(registry::find_block(release, "minecraft:barrier").value(), {}).value());
        std::map<std::uint32_t, std::uint16_t> known;
        const auto entry = [&](gameplay::BlockState state) {
            const auto [it, fresh] = known.try_emplace(state.raw());
            if (!fresh) return it->second;
            const auto id = gameplay::physics::registry_state_of(state);
            if (!id || !registry::block_entity_type(*id).empty()) state = stand_in;
            auto at = std::ranges::find(palette, state);
            if (at == palette.end()) {
                if (palette.size() >= Terrain::material_limit) throw std::invalid_argument("too many live materials");
                at = palette.insert(at, state);
            }
            return it->second = static_cast<std::uint16_t>(at - palette.begin());
        };
        for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z) {
            auto& cells = columns[{x, z}];
            cells.resize(static_cast<std::size_t>(shape.height) * 256);
            for (int i = 0; i < static_cast<int>(cells.size()); ++i)
                cells[static_cast<std::size_t>(i)] =
                    entry(window.block({x * 16 + i % 16, shape.min_y + i / 256, z * 16 + i / 16 % 16}));
        }
    }
};

class Generator final : public gameplay::WorldGenerator {
    const VersionBundle& bundle_;
    const data::DataPacks& packs_;
    Terrain::Handle terrain_;
    std::array<VersionBundle, dimension_count> levels_;
    using Compiled = std::expected<features::LiveFeature, GenerationError>;
    mutable std::mutex lock_;
    mutable std::map<std::pair<DimensionId, std::string>, Compiled, std::less<>> features_;

    const Terrain* level(DimensionId id) const { return terrain_ ? terrain_->select(id) : nullptr; }
    const StructurePlacer* placer(DimensionId id) const {
        const auto* field = level(id);
        return field ? dynamic_cast<const StructurePlacer*>(field->structures().get()) : nullptr;
    }

    Compiled feature_of(DimensionId id, const std::string& name) const {
        const std::lock_guard guard(lock_);
        const auto key = std::pair{id, name};
        if (const auto it = features_.find(key); it != features_.end()) return it->second;
        const auto compile = [&]() -> Compiled {
            BiomeMap biomes;
            const auto& local = levels_[static_cast<std::size_t>(id)];
            if (const auto* field = level(id)) biomes.field = field->biomes();
            const auto* program = placer(id);
            try {
                return features::compile_live_feature(local, packs_, name, local.world,
                                                      program ? program->generated() : local.world, biomes);
            } catch (const std::invalid_argument& error) {
                return std::unexpected(GenerationError{unsupported, error.what()});
            }
        };
        return features_.emplace(key, compile()).first->second;
    }

    // Runs one placement on the live columns and collects what it changed.
    template <class Run>
    Result place(DimensionId id, const gameplay::GenerationWindow& window, Run&& run) const {
        const auto* program = placer(id);
        if (!program) return std::unexpected(GenerationError{unsupported, "this level has no structure generator"});
        const auto* field = level(id);
        const auto& local = levels_[static_cast<std::size_t>(id)];
        std::shared_ptr<const Canvas> canvas;
        try {
            const auto painted = run(*program, [&](const gameplay::StructureBox& box) {
                const std::array<std::string, 1> ground{"minecraft:stone"};
                const auto base = Terrain::create(local, terrain_seed_, ground, [size = local.world.height * 256](ChunkPos) {
                    return Terrain::Cells(static_cast<std::size_t>(size));
                }, field->biomes(), field->sea_level()).value();
                canvas = std::make_shared<const Canvas>(*base, local.schema.content_release, box, window);
                return Terrain::with_features(local, base, canvas->palette, [canvas, size = local.world.height * 256](ChunkPos pos) {
                    const auto known = canvas->columns.find(pos);
                    return known == canvas->columns.end() ? Terrain::Cells(static_cast<std::size_t>(size)) : known->second;
                });
            });
            if (!painted) return std::unexpected(painted.error());
            GeneratedPlacement result;
            const auto palette = painted->ground->palette();
            for (const auto& [pos, before] : canvas->columns) {
                Terrain::FluidUpdates turns;
                const auto cells = painted->ground->column(pos, &turns);
                const auto objects = painted->ground->initial_blocks(pos, cells);
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    if (cells[i] == before[i]) continue;
                    const auto n = static_cast<int>(i);
                    const BlockPos at{pos.x * 16 + n % 16, local.world.min_y + n / 256, pos.z * 16 + n / 16 % 16};
                    auto& block = result.blocks.emplace_back(at, palette[cells[i]]);
                    if (const auto object = objects.find(at); object != objects.end())
                        block.object = std::make_shared<const gameplay::BlockEntity>(object->second);
                }
                for (const auto& turn : turns)
                    result.turns.push_back({turn.pos, turn.delay ? std::optional<std::int32_t>(*turn.delay) : std::nullopt, !turn.block});
                for (auto& actor : painted->ground->initial_entities(pos, window.day_time))
                    result.residents.push_back(std::make_shared<const gameplay::Entity>(std::move(actor)));
            }
            if (result.blocks.empty() && result.residents.empty())
                return std::unexpected(GenerationError{refused, "the structure placed nothing"});
            return result;
        } catch (const Unloaded&) {
            return std::unexpected(GenerationError{unloaded, "the structure reaches a column that is not loaded"});
        } catch (const std::invalid_argument& error) {
            return std::unexpected(GenerationError{unsupported, error.what()});
        }
    }

    static constexpr std::array<std::string_view, 3> kinds{"worldgen/configured_feature", "worldgen/template_pool",
                                                           "worldgen/structure"};
    std::uint64_t terrain_seed_{};

public:
    Generator(const VersionBundle& bundle, const data::DataPacks& packs, Terrain::Handle terrain, std::uint64_t seed)
        : bundle_(bundle), packs_(packs), terrain_(std::move(terrain)), levels_{bundle, bundle, bundle}, terrain_seed_(seed) {
        for (const auto id : level_order) levels_[static_cast<std::size_t>(id)].world = bundle_.shape(id);
    }

    bool contains(Kind kind, std::string_view id) const override {
        const auto* entries = packs_.resources(kinds[static_cast<std::size_t>(kind)]);
        return entries && entries->contains(std::string(id));
    }

    Result feature(DimensionId id, std::string_view name, BlockPos at, const gameplay::GenerationWindow& window,
                   gameplay::LevelRandom& random) const override {
        if (!contains(Kind::feature, name)) return std::unexpected(GenerationError{unknown, "no such feature"});
        const auto run = feature_of(id, std::string(name));
        if (!run) return std::unexpected(run.error());
        return (*run)(at, window, random);
    }

    Result jigsaw(DimensionId id, const gameplay::JigsawRequest& request, const gameplay::GenerationWindow& window,
                  gameplay::LevelRandom& random) const override {
        if (!contains(Kind::pool, request.pool)) return std::unexpected(GenerationError{unknown, "no such pool"});
        if (request.depth < 0 || !levels_[static_cast<std::size_t>(id)].world.contains_y(request.pos.y))
            return std::unexpected(GenerationError{refused, "invalid jigsaw request"});
        return place(id, window, [&](const StructurePlacer& program, const StructurePlacer::Live& live) {
            return program.place_pool(request, random, live, packs_);
        });
    }

    Result structure(DimensionId id, std::string_view name, BlockPos at, const gameplay::GenerationWindow& window,
                     gameplay::LevelRandom&) const override {
        if (!contains(Kind::structure, name)) return std::unexpected(GenerationError{unknown, "no such structure"});
        return place(id, window, [&](const StructurePlacer& program, const StructurePlacer::Live& live) {
            return program.place_start(name, chunk_of(at), live, packs_);
        });
    }
};
} // namespace

gameplay::WorldGenerator::Handle world_generator(const VersionBundle& bundle, const data::DataPacks& packs,
                                                 gameplay::Terrain::Handle terrain, std::uint64_t seed) {
    return std::make_shared<const Generator>(bundle, packs, std::move(terrain), seed);
}

} // namespace circuit::server
