// SPDX-License-Identifier: AGPL-3.0-only
#include "oracle_engine.hpp"
#include "../support/light_reference.hpp"
#include "../../src/gameplay/places.hpp"
#include <stdexcept>
#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace circuit::oracle {
namespace {
using contracts::BlockPos;
using contracts::ChunkKey;
using contracts::ChunkPos;
using contracts::DimensionId;
using contracts::ErrorCode;

const gameplay::LevelDump* find_level(const gameplay::WorldDump& d, DimensionId level) {
    for (const auto& l : d.levels)
        if (l.dimension == level) return &l;
    return nullptr;
}

class OracleEngine final : public runtime::Engine {
public:
    OracleEngine(const contracts::VersionBundle& bundle, std::uint64_t seed, const runtime::EngineOptions& options,
                 const gameplay::WorldDump* state)
        : bundle_(bundle),
          oracle_(state ? std::make_unique<Oracle>(bundle, seed, *state, options.data, options.level_random_seed, options.sequence_seed,
                                                  options.overworld_floor_y, options.chunk_lifecycle == runtime::ChunkLifecycle::live,
                                                  options.flat_layers, options.void_start_platform, options.flat_tree, options.overworld_spawn, options.overworld_spawn_angle, options.terrain,
                                                  options.native_plains_habitat, options.flat_biome, options.store_number,
                                                  options.structure_programs)
                        : std::make_unique<Oracle>(bundle, seed, options.data, options.level_random_seed, options.sequence_seed,
                                                  options.overworld_floor_y, options.chunk_lifecycle == runtime::ChunkLifecycle::live,
                                                  options.flat_layers, options.void_start_platform, options.flat_tree, options.overworld_spawn, options.overworld_spawn_angle, options.terrain,
                                                  options.native_plains_habitat, options.flat_biome, options.store_number,
                                                  options.structure_programs)),
          sequence_seed_(options.sequence_seed.value_or(static_cast<std::int64_t>(seed))),
          after_(oracle_->dump()), before_(after_) {
        oracle_->interpreter(options.block_interpreter);
        oracle_->generator(options.generator);
        oracle_->entity_loader(options.load_entity);
        oracle_->template_host(options.templates);
    }

    runtime::CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands) override {
        return oracle_->apply_command_prefix(commands);
    }

    void advance(const std::vector<contracts::Command>& commands) override {
        oracle_->advance(commands);
        // This cache describes before_, one turn behind the new dump. Its
        // only world inputs are loaded columns and block states. Compare
        // the two complete snapshots, independently of the runtime feed.
        std::erase_if(light_, [&](const auto& entry) {
            const auto* old = find_level(before_, entry.first);
            const auto* next = find_level(after_, entry.first);
            return !old || !next || old->blocks != next->blocks ||
                   !std::ranges::equal(old->chunks, next->chunks, [](const auto& a, const auto& b) {
                       return a.pos == b.pos && (a.level == gameplay::ChunkLevel::unloaded) ==
                                                (b.level == gameplay::ChunkLevel::unloaded);
                   });
        });
        before_ = std::move(after_);
        after_ = oracle_->dump();
        directories_.clear();
        // The light observed this tick comes from the preceding tick's
        // final blocks. Retain that change set even if nobody read it.
        previous_ = std::move(feed_);
        feed_ = runtime::changes_between(before_, after_);
        candidates_.reset();
        events_.reset();
        dirty_.reset();
    }
    contracts::Tick time() const override { return oracle_->time(); }
    const std::vector<contracts::TraceRecord>& trace() const override {
        require_complete();
        return oracle_->trace();
    }
    gameplay::WorldDump dump() const override {
        require_complete();
        return after_;
    }
    gameplay::BossSnapshot boss_snapshot() const override {
        require_complete();
        return after_.bossbars;
    }
    std::span<const runtime::BossUpdate> boss_updates() const override {
        require_complete();
        return oracle_->boss_updates();
    }
    contracts::editor::TemplateLibrary structure_templates() const override {
        require_complete();
        return after_.templates;
    }
    gameplay::StorageSnapshot storage_snapshot() const override {
        require_complete();
        return after_.command_storage;
    }
    std::vector<std::string> sequence_names() const override {
        require_complete();
        std::vector<std::string> names;
        if (const auto* l = find_level(after_, DimensionId::overworld))
            for (const auto& [name, state] : l->sequences) names.push_back(name);
        return names;
    }
    std::optional<gameplay::RandomSequence> random_sequence(const std::string& id,
                                                            const gameplay::SequenceIdHash& hash) const override {
        require_complete();
        if (const auto* l = find_level(after_, contracts::DimensionId::overworld))
            for (const auto& [name, state] : l->sequences) if (name == id) return state;
        return gameplay::RandomSequence::create(sequence_seed_, hash, after_.sequence_settings);
    }
    std::vector<std::string> scheduled_functions() const override {
        require_complete();
        std::vector<std::string> names;
        for (const auto& entry : after_.schedule.entries()) names.push_back(entry.tag ? "#" + entry.id : entry.id);
        std::ranges::sort(names);
        names.erase(std::ranges::unique(names).begin(), names.end());
        return names;
    }
    const gameplay::RaidState* raids() const override {
        require_complete();
        return &after_.raids;
    }
    std::span<const runtime::StorageUpdate> storage_updates() const override {
        require_complete();
        return oracle_->storage_updates();
    }
    std::span<const runtime::PlacementUpdate> placement_updates() const override {
        require_complete();
        return oracle_->placement_updates();
    }
    gameplay::ScoreSnapshot score_snapshot() const override {
        require_complete();
        return after_.scores;
    }
    std::span<const runtime::ScoreRelease> score_releases() const override {
        require_complete();
        return oracle_->score_releases();
    }
    const runtime::BlockEffects& block_effects() const override {
        require_complete();
        return oracle_->block_effects();
    }
    std::span<const runtime::ScoreUpdate> score_updates() const override {
        require_complete();
        return oracle_->score_updates();
    }
    runtime::Globals globals() const override {
        require_complete();
        return {after_.weather, after_.day_time, gameplay::game_rule_value(bundle_, after_.game_rules, "doDaylightCycle") != 0,
                after_.default_game_mode, after_.world_spawn, after_.border, after_.difficulty_locked};
    }
    const gameplay::MapData* map(std::int32_t id) const override {
        require_complete();
        const auto it = std::ranges::find(after_.maps, id, &gameplay::MapData::id);
        return it == after_.maps.end() ? nullptr : &*it;
    }
    const runtime::ChangeFeed& changes() const override {
        require_complete();
        return feed_;
    }

    const std::vector<contracts::TraceRecord>& events() const override {
        require_complete();
        if (!events_) events_ = runtime::visible_events(trace());
        return *events_;
    }
    const runtime::PersistenceChanges& persistence() const override {
        require_complete();
        if (!dirty_) dirty_ = runtime::persistence_between(before_, after_);
        return *dirty_;
    }
    const std::vector<ChunkKey>& light_candidates() const override {
        require_complete();
        if (!candidates_) {
            std::set<ChunkKey> sources;
            for (const auto& b : previous_.blocks) sources.insert({b.level, chunk_of(b.pos)});
            for (const auto& [level, pos] : previous_.chunks) sources.insert({level, pos});
            std::set<ChunkKey> affected;
            // Light travels fewer than 16 cells horizontally. A load or
            // unload can alter a neighbour even without a block write.
            for (const auto& [level, pos] : sources) {
                const auto& current = after_.level(level);
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dz = -1; dz <= 1; ++dz) {
                        const ChunkPos target{pos.x + dx, pos.z + dz};
                        if (loaded(current, target)) affected.insert({level, target});
                    }
            }
            candidates_.emplace(affected.begin(), affected.end());
        }
        return *candidates_;
    }
    const gameplay::StructureProgram* structure_program(DimensionId id) const override {
        require_complete();
        return oracle_->structure_program(id);
    }

    void find_place(DimensionId id, gameplay::places::Search& search) const override {
        require_complete();
        if (const auto* level = find_level(after_, id))
            for (const auto& [pos, state] : level->blocks) search.consider(pos, *gameplay::BlockState::decode(state));
    }

    const gameplay::StructureOrigins& structure_origins(DimensionId id) const override {
        require_complete();
        if (id > DimensionId::the_end) throw std::out_of_range("structure directory dimension");
        auto [entry, inserted] = directories_.try_emplace(id);
        if (inserted) {
            if (const auto* level = find_level(after_, id)) {
                for (const auto& column : level->chunks)
                    if (!column.structures.starts().empty()) entry->second.emplace(column.pos, column.structures);
                for (const auto& [pos, data] : level->pending_structures)
                    if (!data.structures().starts().empty()) entry->second.emplace(pos, data.structures());
            }
        }
        return entry->second;
    }
    std::optional<gameplay::ColumnStructures> structure_index(ChunkKey key) const override {
        require_complete();
        const auto* level = find_level(after_, key.dimension);
        if (!level) return std::nullopt;
        const auto& columns = level->chunks;
        const auto it = std::ranges::lower_bound(columns, key.pos, {}, &gameplay::LevelDump::Chunk::pos);
        if (it != columns.end() && it->pos == key.pos) return it->structures;
        const auto pending = level->pending_structures.find(key.pos);
        if (pending != level->pending_structures.end()) return pending->second.structures();
        return std::nullopt;
    }

    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        require_complete();
        const auto& level = after_.level(key.dimension);
        const auto* chunk = loaded(level, key.pos);
        if (!chunk) return std::nullopt;
        runtime::ColumnSnapshot result;
        result.key = key;
        result.generation = chunk->generation;
        result.biomes = chunk->biomes;
        result.tick = after_.time;
        const auto& shape = bundle_.shape(key.dimension);
        result.min_y = shape.min_y;
        using Blocks = runtime::ColumnSnapshot::Blocks;
        std::vector<std::shared_ptr<Blocks>> sections(static_cast<std::size_t>(shape.sections()));
        for (const auto& [pos, raw] : level.blocks) {
            if (chunk_of(pos) != key.pos) continue;
            auto& section = sections[static_cast<std::size_t>((pos.y - shape.min_y) / 16)];
            if (!section) section = std::make_shared<Blocks>();
            (*section)[section_local_index(pos)] = *gameplay::BlockState::decode(raw);
        }
        result.sections.assign(sections.begin(), sections.end());
        for (const auto& entry : level.block_entities)
            if (chunk_of(entry.first) == key.pos) result.block_entities.push_back(entry);
        for (const auto& e : level.entities)
            if (!e.returns && chunk_of(contracts::block_of({e.position.x, 0, e.position.z})) == key.pos)
                result.entities.push_back(e);

        const auto* prior = loaded(before_.level(key.dimension), key.pos);
        if (prior && prior->generation == result.generation) {
            result.light_tick = before_.time;
            const auto& previous = before_.level(key.dimension);
            if (bundle_.rules->id == contracts::portal_rules && shape.sections() <= 30) {
                bool known = true;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (!loaded(previous, {key.pos.x + dx, key.pos.z + dz})) known = false;
                if (known) {
                    std::uint32_t mask = 0;
                    for (const auto& [pos, raw] : previous.blocks) {
                        const auto col = chunk_of(pos);
                        if (std::abs(col.x - key.pos.x) > 1 || std::abs(col.z - key.pos.z) > 1) continue;
                        if (!gameplay::BlockState::decode(raw)->is_air())
                            mask |= std::uint32_t{7} << ((pos.y - shape.min_y) / 16);
                    }
                    result.light_sections = mask;
                }
            }
            auto& packed = light_[key.dimension].packed;
            if (const auto hit = packed.find(key.pos); hit != packed.end()) {
                result.light = hit->second;
                return result;
            }
            result.light.resize(gameplay::light_bounds(bundle_, key.dimension).sections());
            for (std::size_t i = 0; i < result.light.size(); ++i) {
                const auto origin = chunk_origin(key.pos, shape.min_y + static_cast<int>(i) * 16);
                auto& section = result.light[i];
                for (int y = 0; y < 16; ++y)
                    for (int z = 0; z < 16; ++z)
                        for (int x = 0; x < 16; ++x) {
                            const BlockPos pos{origin.x + x, origin.y + y, origin.z + z};
                            const auto [block, sky] = light(key.dimension, pos);
                            const auto index = section_local_index(pos);
                            const auto shift = (index & 1) * 4;
                            section.block[index / 2] |= static_cast<std::uint8_t>(block << shift);
                            section.sky[index / 2] |= static_cast<std::uint8_t>(sky << shift);
                        }
            }
            if (result.light.size() > sections.size() &&
                std::ranges::all_of(result.light.back().block, [](auto byte) { return byte == 0; }))
                result.light.pop_back();
            packed.emplace(key.pos, result.light);
        }
        return result;
    }

    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId level, BlockPos pos) const override {
        require_complete();
        const auto* l = find_level(before_, level);
        if (!l) return std::nullopt;
        const auto it = std::ranges::lower_bound(l->block_entities, pos, {}, [](const auto& e) { return e.first; });
        if (it == l->block_entities.end() || it->first != pos) return std::nullopt;
        const auto& entity = it->second;
        if (entity.kind != gameplay::BlockType::moving_piston) return std::nullopt;
        return gameplay::Motion::unpack(entity.motion);
    }
    const gameplay::BiomeWeather* overworld_weather(std::string_view biome) const override {
        require_complete();
        return oracle_->overworld_weather(biome);
    }
    std::optional<std::int32_t> overworld_sea_level() const override {
        require_complete();
        return oracle_->overworld_sea_level();
    }
    std::string_view biome_at(DimensionId level, BlockPos pos) const override {
        require_complete();
        return oracle_->biome_at(level, pos);
    }
    contracts::Result<gameplay::BlockState> block(DimensionId level, BlockPos pos) const override {
        require_complete();
        const auto& shape = bundle_.shape(level);
        if (!shape.contains_y(pos.y)) return std::unexpected(ErrorCode::out_of_bounds);
        const auto* l = find_level(after_, level);
        if (!l || !loaded(*l, contracts::chunk_of(pos))) return std::unexpected(ErrorCode::unloaded_chunk);
        const auto it = std::ranges::lower_bound(l->blocks, pos, {}, [](const auto& e) { return e.first; });
        if (it == l->blocks.end() || it->first != pos) return gameplay::blocks::air();
        return *gameplay::BlockState::decode(it->second);
    }
    contracts::Result<std::optional<gameplay::BlockEntity>> block_entity(DimensionId level, BlockPos pos) const override {
        require_complete();
        const auto& shape = bundle_.shape(level);
        if (!shape.contains_y(pos.y)) return std::unexpected(ErrorCode::out_of_bounds);
        const auto* l = find_level(after_, level);
        if (!l || !loaded(*l, contracts::chunk_of(pos))) return std::unexpected(ErrorCode::unloaded_chunk);
        const auto it = std::ranges::lower_bound(l->block_entities, pos, {}, [](const auto& e) { return e.first; });
        if (it == l->block_entities.end() || it->first != pos) return std::optional<gameplay::BlockEntity>{};
        return std::optional(it->second);
    }
    const contracts::DispensedEquipment* dispensed_equipment(contracts::OrderKey key) const override {
        const auto& fitted = oracle_->fitted();
        const auto it = fitted.find(key);
        return it == fitted.end() ? nullptr : &it->second;
    }
    const contracts::ItemStack* granted_item(contracts::OrderKey key) const override {
        const auto& granted = oracle_->granted();
        const auto it = granted.find(key);
        return it == granted.end() ? nullptr : &it->second;
    }
    std::span<const gameplay::Criterion> criteria() const override { return oracle_->criteria(); }
    std::span<const gameplay::CartStep> cart_path(contracts::DimensionId level,
                                                  contracts::EntityId id) const override {
        const auto& paths = oracle_->cart_paths();
        const auto it = paths.find({level, id});
        if (it == paths.end()) return {};
        return it->second;
    }
    const gameplay::food::Protection* death_protection(contracts::OrderKey key) const override {
        const auto& protections = oracle_->protections();
        const auto it = protections.find(key);
        return it == protections.end() ? nullptr : &it->second;
    }
    std::optional<gameplay::Entity> appearance(DimensionId level, contracts::EntityId id) const override {
        require_complete();
        const auto& appearances = oracle_->appearances();
        const auto it = appearances.find({level, id});
        if (it == appearances.end()) return std::nullopt;
        return it->second;
    }
    std::optional<DragonBar> dragon_bar() const override {
        require_complete();
        const auto& fight = after_.end_fight;
        if (!fight || fight->killed || !fight->dragon) return {};
        std::optional<DragonBar> result;
        visit_loaded_entities(DimensionId::the_end, [&](const gameplay::Entity& actor) {
            if (actor.kind == gameplay::EntityKind::ender_dragon && actor.uuid == *fight->dragon && !actor.returns)
                result = DragonBar{actor.uuid, actor.dragon().health / 200.f, !fight->audience_clock};
        });
        return result;
    }
    std::optional<gameplay::Entity> entity(DimensionId level, contracts::EntityId id) const override {
        require_complete();
        const auto* l = find_level(after_, level);
        if (!l) return std::nullopt;
        const auto it = std::ranges::lower_bound(l->entities, id, {}, &gameplay::Entity::id);
        if (it == l->entities.end() || it->id != id || it->returns != 0) return std::nullopt;
        if (!loaded(*l, contracts::chunk_of(contracts::block_of(it->position)))) return std::nullopt;
        return *it;
    }
    bool visit_loaded_entities(DimensionId id, const std::function<void(const gameplay::Entity&)>& visit) const override {
        require_complete();
        if (!visit || !contracts::valid_dimension(static_cast<std::uint8_t>(id))) return false;
        if (const auto* level = find_level(after_, id)) {
            for (const auto& e : level->entities)
                if (!e.returns && loaded(*level, contracts::chunk_of(contracts::block_of(e.position)))) visit(e);
        }
        return true;
    }
    // From the blocks at the end of the tick before the last, from scratch
    // around the column read (a column's light depends only on the columns
    // around it).
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId level, BlockPos pos) const override {
        require_complete();
        auto& cache = light_[level];
        if (!cache.world) {
            cache.world.emplace(before_, level);
            const auto shape = gameplay::light_bounds(bundle_, level);
            cache.top = std::min(shape.min_y + shape.height - 1, std::max(cache.world->highest(), shape.min_y) + 16);
        }
        const auto chunk = contracts::chunk_of(pos);
        if (!cache.world->loaded(chunk)) return {0, 0};
        const auto sky = gameplay::has_skylight(bundle_, level);
        if (pos.y > cache.top) return {0, sky ? 15 : 0};
        auto it = cache.columns.find(chunk);
        if (it == cache.columns.end()) {
            std::set<ChunkPos> around;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dz = -1; dz <= 1; ++dz)
                    if (cache.world->loaded({chunk.x + dx, chunk.z + dz})) around.insert({chunk.x + dx, chunk.z + dz});
            it = cache.columns.try_emplace(chunk, *cache.world, around, bundle_.shape(level).min_y, cache.top, sky).first;
        }
        return {it->second.get(gameplay::LightKind::block, pos), it->second.get(gameplay::LightKind::sky, pos)};
    }

    bool entity_occupied(entity::Uuid uuid) const override { return oracle_->entity_occupied(uuid); }

private:
    void require_complete() const {
        if (oracle_->open()) throw std::logic_error("tick has an open command prefix");
    }

    static const gameplay::LevelDump::Chunk* loaded(const gameplay::LevelDump& l, ChunkPos chunk) {
        const auto it = std::ranges::lower_bound(l.chunks, chunk, {}, &gameplay::LevelDump::Chunk::pos);
        return it != l.chunks.end() && it->pos == chunk && it->level != gameplay::ChunkLevel::unloaded ? &*it : nullptr;
    }
    struct LightCache {
        std::optional<test::DumpLightWorld> world;
        std::int32_t top{};
        std::map<ChunkPos, test::ReferenceLight> columns;
        std::map<ChunkPos, std::vector<runtime::SectionLight>> packed;
    };

    const contracts::VersionBundle& bundle_;
    std::unique_ptr<Oracle> oracle_;
    const std::int64_t sequence_seed_;
    gameplay::WorldDump after_, before_;
    mutable std::map<DimensionId, gameplay::StructureOrigins> directories_;
    runtime::ChangeFeed feed_, previous_;
    mutable std::optional<std::vector<contracts::TraceRecord>> events_;
    mutable std::optional<runtime::PersistenceChanges> dirty_;
    mutable std::optional<std::vector<ChunkKey>> candidates_;
    mutable std::map<DimensionId, LightCache> light_;
};
} // namespace

runtime::EngineFactory oracle_engine_factory() {
    return [](const contracts::VersionBundle& bundle, std::uint64_t seed, const runtime::EngineOptions& options,
              const gameplay::WorldDump* state) -> std::unique_ptr<runtime::Engine> {
        return std::make_unique<OracleEngine>(bundle, seed, options, state);
    };
}

} // namespace circuit::oracle
