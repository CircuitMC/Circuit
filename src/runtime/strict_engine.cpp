// SPDX-License-Identifier: AGPL-3.0-only
#include "strict_world.hpp"
#include <stdexcept>
#include <algorithm>

namespace circuit::runtime::detail {
using contracts::ChunkKey;
using contracts::ErrorCode;
using gameplay::LightKind;

StartLight::StartLight(const contracts::VersionBundle& bundle, DimensionId id, const ColumnStore& live)
    : shape_(bundle.shape(id)), light_sections_(gameplay::light_bounds(bundle, id).sections()),
      blocks_(shape_),
      field_(shape_.min_y, light_sections_ * 16, gameplay::has_skylight(bundle, id)) {
    for (const auto pos : live.start_columns()) blocks_.share_start(pos, live);
}

BlockState StartLight::block(BlockPos pos) const {
    // The extra air layer carries light only. Never index the block store
    // above its last physical section, or bridge an unloaded column.
    if (pos.y >= shape_.min_y + shape_.height)
        return pos.y < shape_.min_y + light_sections_ * 16 && loaded(chunk_of(pos))
             ? gameplay::blocks::air() : BlockState::unloaded_sentinel();
    const auto section = blocks_.section(pos);
    return section ? section->at(contracts::section_local_index(pos)) : BlockState::unloaded_sentinel();
}

bool StartLight::loaded(ChunkPos pos) const { return blocks_.generation(pos).has_value(); }

bool StartLight::empty(ChunkPos pos, std::int32_t index) const {
    if (index >= shape_.sections()) return index < light_sections_ && loaded(pos);
    const auto view = blocks_.section(chunk_origin(pos, shape_.min_y + index * 16));
    return view && !view->bits && view->palette[0] == gameplay::blocks::air();
}

// The final changes from tick T become visible only at the start of T+1.
// Bring new columns into the block store first. Keep departing ones readable
// through their last edits, since commands precede unloading in the tick.
// Only loaded columns are here, and all sections but those just edited are
// the ones of the live store.
void StartLight::refresh(DimensionId id, const ChangeFeed& changes, const ColumnStore& live) {
    std::vector<ChunkPos> leaving;
    for (const auto& [level, pos] : changes.chunks) {
        if (level != id) continue;
        const auto* record = live.record(pos);
        const bool present = record && record->level != gameplay::ChunkLevel::unloaded;
        if (present == loaded(pos)) continue;
        last_.reset();
        if (present) blocks_.share_start(pos, live);
        else leaving.push_back(pos);
    }
    std::set<ChunkPos> edited;
    for (const auto& edit : changes.blocks) {
        // An unloaded column brings its blocks along when it returns.
        if (edit.level != id) continue;
        const auto pos = chunk_of(edit.pos);
        if (!loaded(pos)) continue;
        edited.insert(pos);
        // The solver visits only columns already in the field. Others
        // get their final blocks below, before the next sample.
        if (!field_.has(pos)) continue;
        const auto before = block(edit.pos);
        // Keep sharing the packed section for changes such as switching
        // dust or aging crops. Occupancy still follows the final column.
        if (gameplay::light_info(before) == gameplay::light_info(edit.state)) continue;
        blocks_.write(edit.pos, edit.state, [] {});
        field_.change(edit.pos, before, *this);
    }
    for (auto pos : leaving) {
        blocks_.forget(pos);
        edited.erase(pos);
        field_.unload(pos, *this);
        packed_.erase(pos);
    }
    for (auto pos : edited) blocks_.share(pos, live);
    invalidate();
}

void StartLight::invalidate() {
    for (const auto& [pos, index] : field_.take_changed())
        if (auto it = packed_.find(pos); it != packed_.end()) it->second[index].reset();
}

const gameplay::LightField& StartLight::around(ChunkPos pos) {
    if (last_ == pos) return field_;
    last_ = pos;
    if (loaded(pos)) {
        for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) {
                const ChunkPos c{pos.x + dx, pos.z + dz};
                if (!field_.has(c) && loaded(c)) field_.load(c, *this);
            }
    }
    invalidate();
    return field_;
}

void StartLight::copy(ChunkPos pos, std::vector<SectionLight>& out) {
    around(pos);
    // Share the common open-sky and fully dark sections across the cache.
    // Each consumer still receives its own bytes.
    static const auto dark = std::make_shared<const SectionLight>();
    static const auto open = [] {
        auto value = std::make_shared<SectionLight>();
        value->sky.fill(0xff);
        return value;
    }();
    auto& sections = packed_[pos];
    sections.resize(light_sections_);
    out.reserve(sections.size());
    for (int i = 0; i < light_sections_; ++i) {
        auto& saved = sections[i];
        if (!saved) {
            SectionLight bytes;
            if (!field_.section(LightKind::sky, pos, i, bytes.sky) || !field_.section(LightKind::block, pos, i, bytes.block))
                throw std::logic_error("strict: missing light column");
            if (bytes == *open) saved = open;
            else if (bytes == *dark) saved = dark;
            else saved = std::make_shared<SectionLight>(bytes);
        }
        if (i < shape_.sections() || (saved != open && saved != dark)) out.push_back(*saved);
    }
}

StartLight& StrictWorld::light_source(DimensionId id) const {
    auto& cache = lights.at(static_cast<std::size_t>(id));
    if (!cache) cache = std::make_unique<StartLight>(bundle(), id, level(id).store);
    return *cache;
}

std::pair<std::uint8_t, std::uint8_t> StrictWorld::sample(DimensionId id, BlockPos pos) const {
    const auto& source = light_source(id).around(chunk_of(pos));
    const auto shape = gameplay::light_bounds(bundle(), id);
    if (pos.y >= shape.min_y + shape.height && source.has(chunk_of(pos)))
        return {0, gameplay::has_skylight(bundle(), id) ? 15 : 0};
    return {source.get(LightKind::block, pos), source.get(LightKind::sky, pos)};
}

class StrictEngine final : public Engine {
public:
    StrictEngine(const contracts::VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options, const WorldDump* state,
                 bool full_trace)
        : bundle_(bundle), world_(bundle_, seed, options, state) {
        world_.full_trace = full_trace;
    }

    CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands) override {
        return world_.apply_command_prefix(commands, changes_);
    }

    void advance(const std::vector<contracts::Command>& commands) override {
        world_.advance(commands, changes_);
        // The sample now visible was affected by the preceding tick's
        // changes, including those that nobody queried at the time.
        light_sources_ = std::move(changes_);
        changes_ = std::move(world_.published.feed);
        events_.reset();
        candidates_.reset();
    }

    const FaultUnit* fault_unit() const noexcept override { return world_.fault_unit(); }

    Tick time() const override { return world_.open() ? world_.previous.time : world_.current.time; }
    WorldDump dump() const override {
        require_complete();
        return world_.dump();
    }
    std::vector<gameplay::Ticket> saved_tickets() const {
        require_complete();
        return world_.current.tickets;
    }
    Snapshot snapshot() const {
        require_complete();
        return world_.snapshot();
    }
    PackedSnapshot packed_snapshot() const {
        require_complete();
        PackedSnapshot out;
        out.state = world_.snapshot(&out.blocks);
        return out;
    }
    gameplay::BossSnapshot boss_snapshot() const override {
        require_complete();
        return world_.current.bossbars;
    }
    std::span<const BossUpdate> boss_updates() const override {
        require_complete();
        return world_.boss_updates;
    }
    contracts::editor::TemplateLibrary structure_templates() const override {
        require_complete();
        return world_.current.templates;
    }
    gameplay::StorageSnapshot storage_snapshot() const override {
        require_complete();
        return world_.current.command_storage;
    }
    std::vector<std::string> sequence_names() const override {
        require_complete();
        std::vector<std::string> names;
        for (const auto& [name, state] : world_.level(contracts::DimensionId::overworld).sequences) names.push_back(name);
        return names;
    }
    std::optional<gameplay::RandomSequence> random_sequence(const std::string& id,
                                                            const gameplay::SequenceIdHash& hash) const override {
        require_complete();
        return world_.sequence_of(world_.level(contracts::DimensionId::overworld), id, hash);
    }
    std::vector<std::string> scheduled_functions() const override {
        require_complete();
        std::set<std::string> names;
        for (const auto& entry : world_.current.schedule.entries()) names.insert((entry.tag ? "#" : "") + entry.id);
        return {names.begin(), names.end()};
    }
    std::span<const StorageUpdate> storage_updates() const override {
        require_complete();
        return world_.storage_updates;
    }
    std::span<const PlacementUpdate> placement_updates() const override {
        require_complete();
        return world_.placement_updates;
    }
    gameplay::ScoreSnapshot score_snapshot() const override {
        require_complete();
        return world_.current.scores;
    }
    std::span<const ScoreRelease> score_releases() const override {
        require_complete();
        return world_.score_releases;
    }
    const BlockEffects& block_effects() const override {
        require_complete();
        return world_.block_effects;
    }
    std::span<const ScoreUpdate> score_updates() const override {
        require_complete();
        return world_.score_updates;
    }
    Globals globals() const override {
        require_complete();
        const auto& state = world_.current;
        return {state.weather, state.day_time, gameplay::game_rule_value(bundle_, state.game_rules, "doDaylightCycle") != 0,
                state.default_game_mode, state.world_spawn, state.border, state.difficulty_locked};
    }
    const gameplay::MapData* map(std::int32_t id) const override {
        require_complete();
        return world_.saved_map(id);
    }
    const std::vector<contracts::TraceRecord>& trace() const override {
        require_complete();
        static const std::vector<contracts::TraceRecord> empty;
        return world_.full_trace ? world_.records : empty;
    }
    const ChangeFeed& changes() const override {
        require_complete();
        return changes_;
    }
    const std::vector<contracts::TraceRecord>& events() const override {
        require_complete();
        if (!world_.full_trace) return world_.records;
        if (!events_) events_ = visible_events(trace());
        return *events_;
    }
    const PersistenceChanges& persistence() const override {
        require_complete();
        return world_.published.dirty;
    }
    CloseWork close_work() const override {
        require_complete();
        return world_.published.work;
    }
    const std::vector<ChunkKey>& light_candidates() const override {
        require_complete();
        if (!candidates_) {
            std::set<ChunkKey> sources, affected;
            for (const auto& b : light_sources_.blocks) sources.insert({b.level, chunk_of(b.pos)});
            for (const auto& [id, pos] : light_sources_.chunks) sources.insert({id, pos});
            for (const auto& [id, c] : sources) {
                const auto& store = world_.level(id).store;
                for (int x = c.x - 1; x <= c.x + 1; ++x)
                    for (int z = c.z - 1; z <= c.z + 1; ++z)
                        if (store.generation({x, z})) affected.insert({id, {x, z}});
            }
            candidates_.emplace(affected.begin(), affected.end());
        }
        return *candidates_;
    }

    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId id, BlockPos pos) const override {
        require_complete();
        const auto motion = world_.level(id).store.start_piston(pos);
        if (!motion) return std::nullopt;
        return gameplay::Motion::unpack(*motion);
    }
    const gameplay::BiomeWeather* overworld_weather(std::string_view biome) const override {
        require_complete();
        return world_.overworld_weather(biome);
    }
    std::optional<std::int32_t> overworld_sea_level() const override {
        require_complete();
        return world_.overworld_sea_level();
    }
    std::string_view biome_at(DimensionId id, BlockPos pos) const override {
        require_complete();
        return world_.biome_at(id, pos);
    }
    contracts::Result<BlockState> block(DimensionId id, BlockPos pos) const override {
        require_complete();
        if (!bundle_.shape(id).contains_y(pos.y)) return std::unexpected(ErrorCode::out_of_bounds);
        const auto view = world_.level(id).store.section(pos);
        if (!view) return std::unexpected(ErrorCode::unloaded_chunk);
        return view->at(contracts::section_local_index(pos));
    }
    contracts::Result<std::optional<BlockEntity>> block_entity(DimensionId id, BlockPos pos) const override {
        require_complete();
        if (const auto result = block(id, pos); !result) return std::unexpected(result.error());
        if (auto* be = world_.level(id).find(pos)) return std::optional(*be);
        return std::optional<BlockEntity>{};
    }
    std::optional<PlayerInventory> player(PlayerKey key) const override {
        require_complete();
        return world_.saved_player(key);
    }
    const contracts::DispensedEquipment* dispensed_equipment(contracts::OrderKey key) const override {
        const auto& fitted = world_.fitted;
        const auto it = fitted.find(key);
        return it == fitted.end() ? nullptr : &it->second;
    }
    const contracts::ItemStack* granted_item(contracts::OrderKey key) const override {
        const auto& granted = world_.granted;
        const auto it = granted.find(key);
        return it == granted.end() ? nullptr : &it->second;
    }
    std::span<const gameplay::Criterion> criteria() const override { return world_.criteria; }
    std::span<const gameplay::CartStep> cart_path(contracts::DimensionId level,
                                                  contracts::EntityId id) const override {
        const auto& paths = world_.cart_paths;
        const auto it = paths.find({level, id});
        if (it == paths.end()) return {};
        return it->second;
    }
    const gameplay::food::Protection* death_protection(contracts::OrderKey key) const override {
        const auto it = world_.protections.find(key);
        return it == world_.protections.end() ? nullptr : &it->second;
    }
    std::optional<Entity> appearance(DimensionId level, EntityId id) const override {
        require_complete();
        const auto it = world_.appearances.find({level, id});
        if (it == world_.appearances.end()) return std::nullopt;
        return it->second;
    }
    const gameplay::RaidState* raids() const override {
        require_complete();
        return &world_.current.raids;
    }
    std::optional<DragonBar> dragon_bar() const override {
        require_complete();
        const auto& fight = world_.current.end_fight;
        if (!fight || fight->killed || !fight->dragon) return {};
        const auto& end = world_.level(DimensionId::the_end);
        const auto show = [&](const Entity* actor) -> std::optional<DragonBar> {
            if (!actor || actor->kind != gameplay::EntityKind::ender_dragon || actor->returns ||
                actor->uuid != *fight->dragon || !end.store.generation(contracts::chunk_of(contracts::block_of(actor->position))))
                return {};
            return DragonBar{actor->uuid, actor->dragon().health / 200.f, !fight->audience_clock};
        };
        if (const auto found = end.shooters.find(*fight->dragon); found != end.shooters.end())
            return show(end.find(found->second));
        return {};
    }
    std::optional<Entity> entity(DimensionId id, EntityId key) const override {
        require_complete();
        if (auto* e = world_.level(id).find(key)) return *e;
        return std::nullopt;
    }
    std::optional<std::vector<const Entity*>> entities_near(DimensionId id, BlockPos center,
                                                            std::uint8_t radius) const override {
        require_complete();
        if (!contracts::within_border(center) || !contracts::valid_dimension(static_cast<std::uint8_t>(id)))
            return std::nullopt;
        auto& store = world_.level(id).store;
        const BlockPos low{center.x - radius, 0, center.z - radius}, high{center.x + radius, 0, center.z + radius};
        const auto first = chunk_of(low), last = chunk_of(high);
        std::vector<const Entity*> found;
        for (int x = first.x; x <= last.x; ++x)
            for (int z = first.z; z <= last.z; ++z) {
                if (!store.generation({x, z})) continue;
                const auto* column = store.payload({x, z});
                if (!column) continue;
                for (const auto& e : column->entities) {
                    if (e->returns) continue;
                    const auto p = block_of(e->position);
                    if (p.x >= low.x && p.x <= high.x && p.z >= low.z && p.z <= high.z) found.push_back(e.get());
                }
            }
        return found;
    }
    bool visit_loaded_entities(DimensionId id, const std::function<void(const Entity&)>& visit) const override {
        require_complete();
        if (!visit || !contracts::valid_dimension(static_cast<std::uint8_t>(id))) return false;
        auto& level = world_.level(id);
        // Border columns also support reads. Entity ticking alone omits
        // them, and by_id also contains entities in suspended columns.
        for (const auto& [pos, levels] : level.loaded) {
            const auto* column = level.store.payload(pos);
            if (!column) continue;
            for (const auto& entity : column->entities)
                if (!entity->returns) visit(*entity);
        }
        return true;
    }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId id, BlockPos pos) const override {
        require_complete();
        return world_.sample(id, pos);
    }

    const gameplay::StructureProgram* structure_program(DimensionId dimension) const override {
        require_complete();
        if (dimension > DimensionId::the_end) return nullptr;
        return world_.structure_programs[static_cast<std::size_t>(dimension)].get();
    }

    const gameplay::StructureOrigins& structure_origins(DimensionId dimension) const override {
        require_complete();
        if (dimension > DimensionId::the_end) throw std::out_of_range("structure directory dimension");
        return world_.level(dimension).store.structure_origins();
    }

    void find_place(DimensionId dimension, gameplay::places::Search& search) const override {
        require_complete();
        if (dimension <= DimensionId::the_end) world_.level(dimension).store.find_place(search);
    }

    std::optional<gameplay::ColumnStructures> structure_index(ChunkKey key) const override {
        require_complete();
        if (key.dimension > DimensionId::the_end) return std::nullopt;
        const auto& store = world_.level(key.dimension).store;
        if (const auto* c = store.record(key.pos)) return c->structures;
        const auto& pending = store.pending_structures();
        if (const auto it = pending.find(key.pos); it != pending.end()) return it->second.structures();
        return std::nullopt;
    }

    std::optional<ColumnSnapshot> column_light(ChunkKey key) const override {
        require_complete();
        const auto [id, c] = key;
        auto& store = world_.level(id).store;
        const auto generation = store.generation(c);
        if (!generation) return std::nullopt;

        ColumnSnapshot out;
        out.key = key;
        out.generation = generation->value;
        out.tick = time();
        const auto& shape = bundle_.shape(id);
        out.min_y = shape.min_y;
        out.sections.resize(shape.sections());
        if (const auto old = store.start_generation(c); old && old->value == out.generation) {
            out.light_tick = world_.previous.time;
            auto& source = world_.light_source(id);
            source.copy(c, out.light);
            if (bundle_.rules->id == contracts::portal_rules) out.light_sections = source.coverage(c);
        }
        return out;
    }

    std::optional<ColumnSnapshot> column(ChunkKey key) const override {
        auto column = column_light(key);
        if (!column) return std::nullopt;
        auto& out = *column;
        const auto [id, c] = key;
        auto& store = world_.level(id).store;
        const auto& shape = bundle_.shape(id);
        out.biomes = store.record(c)->biomes;
        for (int i = 0; i < shape.sections(); ++i) {
            const auto view = store.section(chunk_origin(c, out.min_y + i * 16));
            if (!view || !view->bits) continue;
            auto cells = std::make_shared<ColumnSnapshot::Blocks>();
            bool present = false;
            for (std::uint32_t j = 0; j < cells->size(); ++j) {
                (*cells)[j] = view->at(j);
                present |= (*cells)[j] != gameplay::blocks::air();
            }
            if (present) out.sections[i] = std::move(cells);
        }
        if (auto* data = store.payload(c)) {
            for (const auto& [pos, be] : data->block_entities) out.block_entities.emplace_back(pos, *be);
            for (const auto& e : data->entities)
                if (!e->returns) out.entities.push_back(*e);
            std::ranges::sort(out.block_entities, {}, [](const auto& e) { return e.first; });
            std::ranges::sort(out.entities, {}, &Entity::id);
        }
        return column;
    }

    std::optional<std::uint32_t> generation(ChunkKey key) const override {
        require_complete();
        const auto value = world_.level(key.dimension).store.generation(key.pos);
        return value ? std::optional(value->value) : std::nullopt;
    }

    bool entity_occupied(entity::Uuid uuid) const override { return world_.entity_occupied(uuid); }

private:
    void require_complete() const {
        if (world_.open()) throw std::logic_error("tick has an open command prefix");
    }

    contracts::VersionBundle bundle_;
    StrictWorld world_;
    ChangeFeed changes_, light_sources_;
    mutable std::optional<std::vector<contracts::TraceRecord>> events_;
    mutable std::optional<std::vector<ChunkKey>> candidates_;
};

} // namespace circuit::runtime::detail

namespace circuit::runtime {

std::vector<gameplay::Ticket> saved_tickets(const Engine& engine) {
    if (const auto* strict = dynamic_cast<const detail::StrictEngine*>(&engine)) return strict->saved_tickets();
    return engine.dump().tickets;
}

Snapshot snapshot(const Engine& engine) {
    if (const auto* strict = dynamic_cast<const detail::StrictEngine*>(&engine)) return strict->snapshot();
    return [state = engine.dump()]() mutable { return std::move(state); };
}

PackedSnapshot packed_snapshot(const Engine& engine) {
    if (const auto* strict = dynamic_cast<const detail::StrictEngine*>(&engine)) return strict->packed_snapshot();
    return {snapshot(engine)};
}

EngineFactory strict_engine_factory() {
    return [](const contracts::VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options, const gameplay::WorldDump* state) {
        return std::make_unique<detail::StrictEngine>(bundle, seed, options, state, true);
    };
}

EngineFactory server_engine_factory() {
    return [](const contracts::VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options, const gameplay::WorldDump* state) {
        return std::make_unique<detail::StrictEngine>(bundle, seed, options, state, false);
    };
}

} // namespace circuit::runtime
