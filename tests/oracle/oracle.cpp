// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/avatars.hpp>
#include "../../src/gameplay/entity_turn.hpp"
#include "../../src/gameplay/arrow_clock.hpp"
#include "../../src/gameplay/passive_spawn.hpp"
#include "oracle.hpp"
#include <circuit/gameplay/biome_zoom.hpp>
#include <circuit/runtime/biome_seed.hpp>
#include "../../src/gameplay/pearl_resume.hpp"
#include "../../src/gameplay/item_travel.hpp"
#include "../../src/gameplay/player_travel.hpp"
#include "../../src/gameplay/player_spawn.hpp"
#ifdef CIRCUIT_BENCH_RESOURCES
#include "../../tools/bench/resources.hpp"
#endif
#include "../support/light_reference.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

namespace circuit::oracle {
using namespace circuit::gameplay;
using contracts::BlockPos;
using contracts::ChunkPos;
using contracts::DimensionId;
using contracts::EntityId;
using contracts::Phase;
using contracts::Tick;
using contracts::TickList;
using contracts::TraceKind;

class Oracle::Context final : public RuleContext {
public:
    explicit Context(Oracle& o) : RuleContext(o.bundle_, o.data_.get()), o_(o) {}

    void begin_root(Phase phase, std::uint64_t root) {
        phase_ = phase;
        phase_level_ = dimension();
        root_ = root;
        seq_ = 0;
        updater().reset();
    }
    void use_level(DimensionId level) noexcept { enter(level); }

    // Commands are inputs between ticks: they observe the previous tick's time.
    Tick now() const override { return phase_ == Phase::commands ? o_.time_ - 1 : o_.time_; }

    std::string_view biome_at(BlockPos pos) const override {
        if (!in_world(world(), pos)) return {};
        const auto cell = biome_zoom::sample(o_.biome_seed_, pos);
        const BlockPos first{4 * cell.x, 4 * cell.y, 4 * cell.z};
        const auto at = contracts::chunk_of(first);
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), at}, r->reads);
#endif
        const int h = std::clamp(first.y - world().min_y, 0, world().height - 1);
        const int x = (first.x - 16 * at.x) / 4, z = (first.z - 16 * at.z) / 4;
        const auto idx = static_cast<std::size_t>((h / 4 * 4 + z) * 4 + x);
        const auto& map = o_.at(dimension()).chunks;
        const auto found = map.find(at);
        if (found != map.end() && found->second.biomes) {
            const auto& saved = found->second.biomes;
            const auto slot = saved.cells().empty() ? 0 : saved.cells()[idx];
            return saved.palette()[slot];
        }
        if (dimension() == DimensionId::the_nether) return "minecraft:nether_wastes";
        if (dimension() == DimensionId::the_end) return "minecraft:the_end";
        if (!o_.spatial_ || !o_.spatial_->biomes()) return o_.flat_biome_;
        if (!contracts::within_border(first)) return {};
        const auto& field = *o_.spatial_->biomes();
        const auto cells = field.column(at);
        return field.palette()[cells[idx]];
    }

    // The oracle never points the cursor: every read comes here.
    BlockState load_block(BlockPos pos) override {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->reads);
#endif
        if (!in_world(world(), pos) || lv().level(contracts::chunk_of(pos)) == ChunkLevel::unloaded)
            return BlockState::unloaded_sentinel();
        const auto it = lv().blocks.find(pos);
        return it == lv().blocks.end() ? blocks::air() : it->second;
    }
    void write_block(BlockPos pos, BlockState state) override {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), contracts::chunk_of(pos)}, r->writes);
#endif
        const auto before = block(pos);
        if (before.is_unloaded()) throw std::logic_error("oracle: write to unloaded position");
        if (!(gameplay::light_info(before) == gameplay::light_info(state))) ++lv().light_version;
        if (o_.live_columns_ && phase_ == Phase::commands) lv().access.write(contracts::chunk_of(pos));
        const std::pair key{contracts::chunk_of(pos), (pos.y - world().min_y) >> 4};
        if (gameplay::ticks_section_randomly(before) && --lv().random_ticking[key] == 0) lv().random_ticking.erase(key);
        if (gameplay::ticks_section_randomly(state)) ++lv().random_ticking[key];
        if (state.is_air()) lv().blocks.erase(pos);
        else lv().blocks[pos] = state;
    }
    std::uint8_t light(BlockPos pos) override { return o_.light(dimension(), pos); }
    std::uint8_t sky_light(BlockPos pos) override { return o_.light(dimension(), pos, gameplay::LightKind::sky); }
    std::uint8_t block_light(BlockPos pos) override { return o_.light(dimension(), pos, gameplay::LightKind::block); }
    bool player_near(ChunkPos chunk) override { return gameplay::player_near(lv().presences, chunk); }
    std::optional<gameplay::Presence> nearest_player(contracts::Vec3 at, double range) override {
        return gameplay::nearest_player(lv().presences, at, range);
    }
    std::optional<gameplay::Presence> presence_of(contracts::PlayerKey player) override {
        const auto it = lv().presences.find(player);
        return it == lv().presences.end() ? std::nullopt : std::optional(it->second);
    }
    bool final_ids() const noexcept override { return true; }
    bool hold_pearl(ChunkPos pos) override {
        if (!o_.tickets_.hold_pearl(pos, dimension(), o_.time_, o_.bundle_.limits)) return false;
        lv().last_active = o_.time_;
        o_.apply_levels(dimension());
        return true;
    }
    bool section_ticks_randomly(ChunkPos chunk, std::int32_t section) override {
        return lv().random_ticking.contains({chunk, section});
    }
    std::uint8_t difficulty() override { return o_.difficulty_; }
    Sky sky() override { return {o_.day_time_, o_.sky_darken_}; }
    std::int32_t game_rule(std::string_view name) override { return game_rule_value(o_.bundle_, o_.game_rules_, name); }
    std::optional<contracts::Generation> chunk_generation(ChunkPos chunk) override {
        if (lv().level(chunk) == ChunkLevel::unloaded) return std::nullopt;
        return lv().chunks.at(chunk).generation;
    }

    std::uint32_t target_at(TickList list, BlockPos pos, BlockType& type) {
        if (list == TickList::fluid && o_.identities_ && o_.bundle_.rules->id == contracts::portal_rules) {
            const auto target = fluid_ticks::target(load_block(pos));
            if (fluid_ticks::is_water(target)) type = BlockType::water;
            if (fluid_ticks::is_lava(target)) type = BlockType::other;
            return target;
        }
        if (list == TickList::block && type == BlockType::other && o_.bundle_.rules->id == contracts::portal_rules)
            return registry_tick_target(load_block(pos));
        return 0;
    }
    bool has_tick(TickList list, BlockPos pos, BlockType type) override {
        const TickKey key{pos, type};
        if (list == TickList::block && lv().drained.contains(key)) return true;
        const auto& index = lv().tick_index[static_cast<int>(list)];
        const auto original = type;
        const auto target = target_at(list, pos, type);
        if (original != type) {
            const auto coarse = index.find(key);
            if (coarse != index.end() && coarse->second.contains(0)) return true;
        }
        const auto i = index.find({pos, type});
        if (i == index.end()) return false;
        return !target || i->second.contains(0) || i->second.contains(target);
    }
    void add_tick(TickList list, BlockPos pos, BlockType type, Tick due, std::int8_t priority, std::uint32_t) override {
        if (lv().next_suborder == UINT64_MAX) throw std::overflow_error("oracle: sub-order exhausted");
        const auto l = static_cast<int>(list);
        const auto target = target_at(list, pos, type);
        lv().ticks[l].push_back({pos, type, due, priority, lv().next_suborder++, target});
        lv().tick_index[l][{pos, type}].insert(target);
    }
    bool has_block_event(const BlockEvent& event) override { return lv().pending_events.contains(event); }
    std::size_t torch_turn_offs(BlockPos pos, Tick since, bool add) override {
        return count_turn_offs(lv().turn_offs[contracts::chunk_of(pos)], pos, since, add, now());
    }
    void add_block_event(const BlockEvent& event, std::uint32_t) override {
        lv().events.push_back(event);
        lv().pending_events.insert(event);
    }

    const BlockEntity* peek_block_entity(BlockPos pos) override { return find_block_entity(pos); }
    BlockEntity* block_entity(BlockPos pos) override { return find_block_entity(pos); }
    bool available_block_entity_order() const noexcept override {
        return o_.at(dimension()).next_block_entity_order != UINT64_MAX;
    }
    void create_block_entity(BlockPos pos, BlockType kind) override {
        lv().block_entities[pos] = BlockEntity{kind, lv().next_block_entity_order++,
                                               std::vector<contracts::ItemStack>(container_size(kind)),
                                               BlockEntity::initial_cooldown(kind, bundle())};
    }
    void remove_block_entity(BlockPos pos) override { lv().block_entities.erase(pos); }

    std::vector<EntityId> entities_in_cell(BlockPos cell) override {
        std::vector<EntityId> out;
        if (lv().level(contracts::chunk_of(cell)) == ChunkLevel::unloaded) return out;
        for (const auto& [id, e] : lv().entities)
            if (e.returns == 0 && contracts::block_of(e.position) == cell) out.push_back(id);
        return out;
    }
    std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) override {
        std::vector<EntityId> out;
        for (const auto& [id, e] : lv().entities) {
            const auto p = contracts::block_of(e.position);
            if (p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z
                && lv().level(contracts::chunk_of(p)) != ChunkLevel::unloaded && e.returns == 0)
                out.push_back(id);
        }
        std::ranges::sort(out);
        return out;
    }
    const Entity* peek_entity(EntityId id) override { return find_entity(id); }
    Entity* entity(EntityId id) override { return find_entity(id); }
    bool can_spawn_linked(unsigned count) const override {
        return o_.identities_ && o_.identities_->can_birth({o_.next_entity_id_}, count);
    }
    EntityId spawn_entity(const Entity& prototype) override {
        // Entity ids are counted over all levels.
        if (o_.next_entity_id_ == UINT64_MAX) throw std::overflow_error("oracle: entity ids exhausted");
        const EntityId id{o_.next_entity_id_};
        auto e = prototype;
        e.assign_spawn_id(id);
        if (o_.identities_) e.uuid = o_.identities_->birth(id);
        o_.appearances_.emplace(std::pair{dimension(), id}, e);
        ++o_.next_entity_id_;
        lv().entities[id] = e;
        return id;
    }
    void relocate_entity(EntityId id, contracts::Vec3 position) override {
        if (lv().level(contracts::chunk_of(contracts::block_of(position))) == ChunkLevel::unloaded)
            throw std::logic_error("oracle: relocation into an unloaded chunk");
        lv().entities.at(id).position = position;
    }
    void remove_entity(EntityId id) override {
        auto node = lv().entities.extract(id);
        if (node && o_.identities_) o_.identities_->remove(node.mapped().uuid);
    }

    // Serial: every phase may use them (the engine's other phases only in the
    // region holding the level's random, which runs its roots in this order).
    const PlayerInventory* peek_player(contracts::PlayerKey player) override {
        const auto it = o_.players_.find(player);
        return it == o_.players_.end() ? nullptr : &it->second;
    }
    PlayerInventory& player(contracts::PlayerKey player) override {
        auto [it, fresh] = o_.players_.try_emplace(player);
        if (fresh) it->second.player = player;
        return it->second;
    }
    const MapData* peek_map(std::int32_t id) override {
        const auto it = o_.maps_.find(id);
        return it == o_.maps_.end() ? nullptr : &it->second;
    }
    MapData* map(std::int32_t id) override {
        if (phase_ != Phase::commands) throw std::logic_error("oracle: maps outside the command phase");
        const auto it = o_.maps_.find(id);
        return it == o_.maps_.end() ? nullptr : &it->second;
    }
    std::vector<std::int32_t> map_ids() override {
        if (phase_ != Phase::commands) throw std::logic_error("oracle: maps outside the command phase");
        std::vector<std::int32_t> ids;
        for (const auto& [id, m] : o_.maps_) ids.push_back(id);
        return ids;
    }
    std::int32_t player_pose(contracts::PlayerKey key) const override {
        return o_.batch_ ? o_.batch_->poses.get(key).pose.id() : 0;
    }
    std::optional<std::uint8_t> raised_shield(contracts::PlayerKey key) const override {
        return o_.batch_ ? o_.batch_->poses.get(key).guard : std::nullopt;
    }
    bool land_pearl(contracts::PlayerKey key, contracts::Vec3 to, EntityId id) override {
        const auto from = gameplay::detail::pearl_source(*this, key, to, id);
        if (!from) return false;
        auto& players = o_.at(*from).presences;
        const auto found = players.find(key);
        if (found == players.end()) return false;
        auto moved = found->second;
        const auto destination = dimension();
        if (*from != destination) {
            use_level(*from);
            gameplay::detail::leave_for_pearl(*this, key);
            players.erase(key);
            use_level(destination);
        }
        moved.position = to;
        lv().presences[key] = moved;
        lv().last_active = now();
        gameplay::detail::arrive_by_pearl(*this, key, to, id);
        return true;
    }
    void remove_dead_player(contracts::PlayerKey key) override {
        lv().presences.erase(key);
        if (o_.batch_) {
            o_.batch_->poses.forget(key);
            o_.batch_->hands.erase(key);
            o_.batch_->ignitions.erase(key);
        }
    }
    std::vector<gameplay::Presence> presences() override {
        std::vector<gameplay::Presence> out;
        for (const auto& [key, p] : lv().presences) out.push_back(p);
        return out;
    }
    std::optional<std::int32_t> column_top(std::int32_t x, std::int32_t z) override {
        const BlockPos base{x, world().min_y, z};
        if (!in_world(world(), base) || lv().level(contracts::chunk_of(base)) == ChunkLevel::unloaded) return std::nullopt;
        std::int32_t top = world().min_y - 1;
        const auto& blocks = lv().blocks;
        for (auto it = blocks.lower_bound({x, INT32_MIN, INT32_MIN}); it != blocks.end() && it->first.x == x; ++it)
            if (it->first.z == z && !it->second.is_air()) top = std::max(top, it->first.y);
        return top;
    }
    std::int32_t add_map(MapData data) override {
        data.id = ++o_.last_map_id_;
        o_.maps_.insert_or_assign(data.id, std::move(data));
        return o_.last_map_id_;
    }
    std::int32_t last_map_id() override {
        return o_.last_map_id_;
    }

    std::uint32_t record(TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        const auto seq = seq_++;
        // The command phase precedes every level's phases (OrderKey).
        const auto level = phase_ == Phase::commands ? std::uint8_t{0} : static_cast<std::uint8_t>(phase_level_);
        o_.trace_.push_back({{o_.time_, phase_, root_, seq, level}, kind, pos, a, b, c, dimension()});
        return seq;
    }

    std::optional<gameplay::RandomSequence>
    preview_random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) const override {
        const auto& streams = o_.at(dimension()).sequences;
        if (const auto it = streams.find(id); it != streams.end()) return it->second;
        return gameplay::RandomSequence::create(o_.sequence_seed_, hash, o_.sequence_settings_);
    }
    gameplay::RandomSequence& random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) override {
        auto it = lv().sequences.find(id);
        if (it == lv().sequences.end())
            it = lv().sequences.emplace(id, gameplay::RandomSequence::create(o_.sequence_seed_, hash, o_.sequence_settings_)).first;
        return it->second;
    }

protected:
    gameplay::LevelRandom& level_random() override { return lv().random; }
    std::uint32_t& random_tick_state() override { return lv().random_tick; }

private:
    Level& lv() { return o_.at(dimension()); }
    BlockEntity* find_block_entity(BlockPos pos) {
        if (block(pos).is_unloaded()) return nullptr;
        const auto it = lv().block_entities.find(pos);
        return it == lv().block_entities.end() ? nullptr : &it->second;
    }
    Entity* find_entity(EntityId id) {
        const auto it = lv().entities.find(id);
        if (it == lv().entities.end() || it->second.returns != 0) return nullptr;
        if (lv().level(contracts::chunk_of(contracts::block_of(it->second.position))) == ChunkLevel::unloaded) return nullptr;
        return &it->second;
    }

    Oracle& o_;
    Phase phase_{};
    DimensionId phase_level_{};
    std::uint64_t root_{};
    std::uint32_t seq_{};
};

Oracle::Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, std::shared_ptr<const gameplay::GameData> data,
               std::optional<std::int64_t> level_random_seed, std::optional<std::int64_t> sequence_seed, std::optional<std::int32_t> floor_y,
               bool live_columns, std::span<const FlatLayer> layers, bool void_platform,
               const std::optional<FlatTree>& tree, BlockPos spawn, float heading, Terrain::Handle spatial, bool habitat,
               std::string flat_biome)
    : Oracle(bundle, seed, nullptr, std::move(data), level_random_seed, sequence_seed, floor_y, live_columns, layers, void_platform, tree, spawn, heading, std::move(spatial), habitat, std::move(flat_biome)) {}

Oracle::Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, const WorldDump* state,
               std::shared_ptr<const gameplay::GameData> data, std::optional<std::int64_t> level_random_seed,
               std::optional<std::int64_t> sequence_seed, std::optional<std::int32_t> floor_y,
               bool live_columns, std::span<const FlatLayer> layers, bool void_platform,
               const std::optional<FlatTree>& tree, BlockPos spawn, float heading, Terrain::Handle spatial, bool habitat,
               std::string flat_biome)
    : terrain_base_(floor_y.value_or(bundle.world.min_y)), live_columns_(live_columns), void_platform_(void_platform),
      spatial_(std::move(spatial)), overworld_spawn_(spawn), overworld_spawn_angle_(heading),
      native_plains_habitat_(habitat), flat_biome_(std::move(flat_biome)), biome_seed_(runtime::hashed_world_seed(seed)),
      bundle_(bundle), seed_(seed),
      sequence_seed_(sequence_seed.value_or(static_cast<std::int64_t>(seed))), data_(std::move(data)),
      ctx_(std::make_unique<Context>(*this)) {
    if (!bundle.rules) throw std::invalid_argument("oracle: bundle has no executable rules");
    if (habitat && (bundle.rules->id != contracts::portal_rules || spatial_ || tree ||
                    void_platform || (!floor_y && layers.empty())))
        throw std::invalid_argument("oracle: natural spawning requires a v15 fixed plains generator");
    if (!std::isfinite(heading)) throw std::invalid_argument("oracle: invalid overworld heading");
    if (!contracts::within_border(spawn)) throw std::invalid_argument("oracle: invalid overworld spawn");
    if (spatial_ && (!spatial_->matches(bundle, seed) || floor_y || !layers.empty() || tree || void_platform))
        throw std::invalid_argument("oracle: mismatched spatial generator");
    if (tree && tree->varies()) {
        auto plan = FlatGrove::compile(bundle, layers, *tree, seed);
        if (!plan) throw std::invalid_argument(plan.error());
        grove_ = std::move(*plan);
    } else if (tree) {
        auto cells = flat_decorations(bundle, layers, *tree);
        if (!cells) throw std::invalid_argument(cells.error());
        decorations_ = std::move(*cells);
    }
    if (void_platform && (floor_y || !layers.empty())) throw std::invalid_argument("oracle: conflicting overworld generators");
    if (floor_y) {
        if (!layers.empty()) throw std::invalid_argument("oracle: conflicting overworld generators");
        if (!bundle.shape(DimensionId::overworld).contains_y(*floor_y))
            throw std::invalid_argument("oracle: overworld floor height");
        terrain_.push_back(blocks::stone());
    } else if (!layers.empty()) {
        auto rows = expand_flat_layers(bundle, layers);
        if (!rows) throw std::invalid_argument("oracle: " + rows.error());
        terrain_ = std::move(*rows);
    }
    for (const auto level : contracts::level_order) {
        at(level).random = gameplay::initial_level_random(seed, level, level_random_seed);
        at(level).random_tick = gameplay::initial_random_tick(seed, level, level_random_seed);
    }
    if (state) restore(*state);
    else if (contracts::persistent_rules(bundle.rules->id)) throw std::invalid_argument("oracle: missing persistent world namespace");
}

Oracle::Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, const WorldDump& state,
               std::shared_ptr<const gameplay::GameData> data, std::optional<std::int64_t> level_random_seed,
               std::optional<std::int64_t> sequence_seed, std::optional<std::int32_t> floor_y,
               bool live_columns, std::span<const FlatLayer> layers, bool void_platform,
               const std::optional<FlatTree>& tree, BlockPos spawn, float heading, Terrain::Handle spatial, bool habitat,
               std::string flat_biome)
    : Oracle(bundle, seed, &state, std::move(data), level_random_seed, sequence_seed, floor_y, live_columns, layers, void_platform, tree, spawn, heading, std::move(spatial), habitat, std::move(flat_biome)) {}

void Oracle::restore(const WorldDump& state) {
    const auto bad = [](std::string_view what) { throw std::invalid_argument(std::format("oracle: invalid state: {}", what)); };
    for (const auto& level : state.levels)
        for (const auto& e : level.entities) {
            if (!gameplay::detail::active_in_level(e, bundle_.rules->id, level.dimension, native_plains_habitat_)) bad("invalid or inactive entity kind");
            if (e.has_breeding_activity() && state.started > state.time) bad("future breeding startup");
            if (e.item_owner() && e.last_tick > state.time) bad("future item recipient tick");
            if (e.has_item_portal_state()) {
                if (bundle_.rules->id != contracts::portal_rules) bad("item portal state is not active");
                if (e.last_tick > state.time || !e.item().portal.accepts(level.dimension)) bad("invalid item portal state");
            }
        }
    if (!state.valid_saved_pearls(bundle_)) bad("invalid saved pearl");
    const bool extended_players = bundle_.rules->id == contracts::portal_rules;
    if (state.default_game_mode && (!extended_players || *state.default_game_mode > 3)) bad("default game mode");
    if (!gameplay::valid_avatars(state, contracts::has_player_rules(bundle_.rules->id), extended_players, extended_players)) bad("player avatar");
    if (contracts::persistent_rules(bundle_.rules->id)) identities_.emplace(state);
    else if (state.has_entity_identity()) bad("persistent entity identities require newer rules");
    time_ = state.time;
    next_entity_id_ = state.next_entity_id;
    started_ = state.started;
    for (const auto& [name, value] : state.game_rules)
        if (!check_game_rule(bundle_, {name, value})) bad("game rule");
    if (!state.command_storage.empty()) {
        if (bundle_.rules->id != contracts::portal_rules) bad("inactive command storage");
        if (!command_store_.restore(state.command_storage.image())) bad("command storage");
    }
    if (!state.bossbars.empty()) {
        if (bundle_.rules->id != contracts::portal_rules) bad("inactive boss bars");
        if (!bossbars_.restore(state.bossbars.image())) bad("boss bars");
    }
    if (!state.scores.empty()) {
        if (bundle_.rules->id != contracts::portal_rules) bad("inactive scoreboard");
        auto restored = Scoreboard::restore(state.scores.image());
        if (!restored) bad("scoreboard");
        scoreboard_ = std::move(*restored);
    }
    game_rules_ = state.game_rules;
    if (state.day_time < 0) bad("day time");
    day_time_ = state.day_time;
    if (state.difficulty > contracts::max_difficulty) bad("difficulty");
    difficulty_ = state.difficulty;
    default_game_mode_ = state.default_game_mode;
    if (!valid_weather(state.weather)) bad("weather");
    weather_ = state.weather;
    sequence_settings_ = state.sequence_settings;
    // As the last tick computed it, from the day time before it advanced.
    sky_darken_ = sky_darken(weather_, day_time_ - (game_rule_value(bundle_, game_rules_, "doDaylightCycle") != 0 ? 1 : 0));
    std::optional<DimensionId> previous;
    std::set<EntityId> entity_ids; // over all levels, present or returning
    for (const auto& l : state.levels) {
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(l.dimension))) bad("level");
        if (previous && *previous >= l.dimension) bad("levels out of order");
        previous = l.dimension;
        const auto& shape = bundle_.shape(l.dimension);
        auto& lv = at(l.dimension);
        lv.next_suborder = l.next_suborder;
        lv.next_block_entity_order = l.next_block_entity_order;
        lv.last_active = l.last_active;
        if (l.random > LevelRandom::mask) bad("level random");
        lv.random = LevelRandom::from_state(l.random);
        lv.random_tick = l.random_tick;
        lv.sequences.clear();
        for (const auto& [id, sequence] : l.sequences)
            if (id.empty() || !lv.sequences.emplace(id, sequence).second) bad("random sequence");
        for (const auto& p : l.presences) {
            const bool elsewhere = std::ranges::any_of(levels_, [&](const Level& other) { return other.presences.contains(p.player); });
            if (elsewhere || !lv.presences.emplace(p.player, p).second) bad("a player in two levels");
        }
        for (const auto& c : l.chunks) {
            // Check the column before converting its origin to block coordinates.
            constexpr auto bound = contracts::world_border / 16;
            if (c.pos.x < -bound || c.pos.x >= bound || c.pos.z < -bound || c.pos.z >= bound) bad("column outside world border");
            if ((c.level == ChunkLevel::unloaded && c.resumes != 0) || (c.level != ChunkLevel::unloaded && c.saved_at != 0))
                bad("chunk reload ticks");
            if (c.level != status_of(c.load)) bad("chunk status and load level disagree");
            if (!c.biomes.accepts(l.dimension)) bad("biomes for another dimension");
            if (c.inhabited_time < 0 || (c.inhabited_time && !extended_players)) bad("invalid or inactive inhabited time");
            ChunkInfo info{contracts::Generation{c.generation}, c.level, {c.load, c.simulation}, c.saved_at, c.resumes,
                           c.biomes, c.inhabited_time};
            if (!lv.chunks.emplace(c.pos, info).second) bad("duplicate column");
        }
        const auto column = [&](BlockPos p) {
            if (!shape.contains_y(p.y) || !contracts::within_border(p)) bad("position outside the world");
            const auto chunk = contracts::chunk_of(p);
            if (!lv.chunks.contains(chunk)) bad("position in an unknown column");
            return chunk;
        };
        for (const auto& [pos, raw] : l.blocks) {
            const auto s = BlockState::decode(raw);
            if (!s) bad("block state");
            if (*s == blocks::air()) continue;
            const auto chunk = column(pos);
            lv.blocks[pos] = *s;
            if (ticks_section_randomly(*s)) ++lv.random_ticking[{chunk, (pos.y - shape.min_y) >> 4}];
        }
        if (!l.pending_hoppers_have_blocks()) bad("missing hopper block");
        if (!l.valid_spawners(false, false)) bad("invalid configured spawner");
        for (const auto& [pos, be] : l.block_entities) {
            column(pos);
            if (be.spawner && bundle_.rules->id != contracts::portal_rules) bad("inactive spawner");
            if (!be.valid_cooldown(contracts::has_player_rules(bundle_.rules->id))) bad("block entity cooldown");
            if (!lv.block_entities.emplace(pos, be).second) bad("duplicate block entity");
        }
        // Entities may be above or below the world height (falling out of it),
        // within the bounds the rules can reach; everything else is checked at
        // full width so that ticking a restored state cannot overflow. Below the
        // world, falling blocks and primed TNT fall on until their time is up;
        // other entities are gone a tick after passing 64 below it.
        const double lowest = static_cast<double>(shape.min_y) - 131072.0;
        const double highest = static_cast<double>(shape.min_y) + shape.height + 4096.0;
        for (const auto& e : l.entities) {
            if (!contracts::within_border(e.position) || e.id.value == 0 || e.id.value >= next_entity_id_) bad("entity");
            if (static_cast<std::uint8_t>(e.kind) == 0 || static_cast<std::uint8_t>(e.kind) >= entity_kind_count) bad("entity kind");
            if (e.position.y < lowest || e.position.y >= highest) bad("entity height");
            if (!valid_velocity(e.velocity)) bad("entity velocity");
            if (e.piston_tick > state.time || !contracts::finite(e.piston_push) || std::abs(e.piston_push.x) > 0.51
                || std::abs(e.piston_push.y) > 0.51 || std::abs(e.piston_push.z) > 0.51)
                bad("entity piston push");
            if (!std::isfinite(e.fall_distance) || e.fall_distance < 0.0 || e.fall_distance > highest - lowest) bad("entity fall distance");
            if (const auto fault = entity_payload_fault(e)) bad(*fault);
            const auto owner = lv.chunks.find(contracts::chunk_of(contracts::block_of(e.position)));
            if (animal_species(e.kind) && (owner == lv.chunks.end() || !circuit::gameplay::valid_animal_height(e, shape) || e.last_tick > time_))
                bad("stationary animal host or tick");
            if (!e.supports_animal_variant(bundle_) || !e.supports_animal_attacker(bundle_) ||
                !e.supports_animal_effect_profile(bundle_) || !e.supports_animal_traits(bundle_) ||
                !e.supports_animal_name(bundle_) ||
                !e.supports_egg(bundle_) ||
                (e.kind == EntityKind::egg && (!e.seeded || e.last_tick > time_)))
                bad("invalid player egg");
            if (!e.supports_endermite(bundle_) ||
                (e.kind == EntityKind::endermite && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_)))
                bad("invalid endermite");
            if (!e.supports_pearl(bundle_) ||
                (e.kind == EntityKind::ender_pearl && (!e.seeded || e.last_tick > time_)))
                bad("invalid player ender pearl");
            if (!e.supports_splash(bundle_) ||
                (e.kind == EntityKind::splash && (!e.seeded || e.last_tick > time_)))
                bad("invalid player splash potion");
            if (!e.supports_bottle(bundle_) ||
                (e.kind == EntityKind::experience_bottle && (!e.seeded || e.last_tick > time_)))
                bad("invalid player experience bottle");
            if (!e.supports_item_origin(bundle_) ||
                (e.command_summoned_item() && (owner == lv.chunks.end() || e.last_tick > time_)))
                bad("invalid command item");
            // A freshly spawned drop can land one cell across the edge
            // before its destination has ever been loaded.
            if (owner == lv.chunks.end()) {
                const auto cell = contracts::block_of(e.position);
                bool adjacent = false;
                for (auto d : contracts::horizontal_directions)
                    adjacent |= lv.chunks.contains(contracts::chunk_of(cell.relative(d)));
                if (!adjacent || e.tick_count || e.returns || e.has_item_portal_state() || e.item_owner()) bad("entity in an unknown column");
            }
            if (!entity_ids.insert(e.id).second) bad("duplicate entity id");
            // Only a reloaded column can have an entity waiting to return.
            if (e.returns != 0 && (e.returns <= state.time || owner->second.level == ChunkLevel::unloaded)) bad("entity return");
            lv.entities.emplace(e.id, e);
        }
        std::set<std::uint64_t> suborders;
        for (const auto& t : l.ticks) {
            column(t.tick.pos);
            if (t.list != TickList::block && t.list != TickList::fluid) bad("tick list");
            if (t.tick.suborder >= l.next_suborder || !suborders.insert(t.tick.suborder).second) bad("scheduled tick order");
            const int list = static_cast<int>(t.list);
            if (!valid_tick_target(bundle_, t.list, t.tick)) bad("scheduled tick target");
            auto& targets = lv.tick_index[list][{t.tick.pos, t.tick.block}];
            if (!targets.empty() && (!t.tick.registry_target || targets.contains(0))) bad("ambiguous scheduled tick");
            if (!targets.insert(t.tick.registry_target).second) bad("duplicate scheduled tick");
            lv.ticks[list].push_back(t.tick);
        }
        for (const auto& e : l.block_events) {
            column(e.pos);
            lv.events.push_back(e);
            lv.pending_events.insert(e);
        }
        for (const auto& t : l.turn_offs) {
            if (t.second > state.time) bad("torch turn-off");
            lv.turn_offs[column(t.first)].push_back(t);
        }
        ++lv.light_version;
    }
    for (const auto& t : state.tickets)
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(t.dimension)) || !tickets_.restore(t, bundle_.limits)) bad("ticket");
    const auto valid_stack = [](const contracts::ItemStack& s) {
        if (s.item == 0 && s.count == 0 && s.damage == 0 && s.components.empty()) return true;
        return items::valid(s.item) && s.count >= 1 && s.count <= items::max_stack(s) && items::valid_damage(s);
    };
    for (const auto& p : state.players) {
        if (!valid_stack(p.cursor) || !std::ranges::all_of(p.slots, valid_stack) || !std::ranges::all_of(p.table, valid_stack)
            || p.table_recipe < -1 || !std::ranges::all_of(p.cutter, valid_stack) || p.cutter_recipe < -1
            || !std::ranges::all_of(p.smith, valid_stack) || !std::ranges::all_of(p.grind, valid_stack)
            || !std::ranges::all_of(p.loom, valid_stack) || p.loom_pattern < -1 || p.xp_level < 0 || p.xp_total < 0
            || !std::isfinite(p.xp_progress) || p.xp_progress < 0.0f || p.xp_progress > 1.0f || !std::ranges::all_of(p.anvil, valid_stack)
            || p.anvil_name.size() > 4 * contracts::max_item_name || p.anvil_cost < 0 || !std::ranges::all_of(p.enchant, valid_stack)
            || std::ranges::any_of(p.enchant_costs, [](std::int32_t c) { return c < 0; })
            || std::ranges::any_of(p.enchant_clues, [](std::int32_t c) { return c < -1; })
            || std::ranges::any_of(p.enchant_clue_levels, [](std::int32_t c) { return c < -1; }) || p.drag_stage > 1 || p.drag_type > 2
            || p.drag_slots.size() > 256 || std::ranges::any_of(p.drag_slots, [](std::int16_t s) { return s < 0 || s >= 256; }))
            bad("player inventory");
        if (!players_.emplace(p.player, p).second) bad("duplicate player");
    }
    // Maps of ids up to the last given, each once, of a scale up to 4 in a
    // known dimension, with all their pixels.
    if (state.last_map_id < -1) bad("last map id");
    last_map_id_ = state.last_map_id;
    for (const auto& m : state.maps) {
        if (m.id < 0 || m.id > state.last_map_id || m.scale > max_map_scale
            || !contracts::valid_dimension(static_cast<std::uint8_t>(m.dimension)) || m.colors.size() != map_pixels)
            bad("map");
        if (!maps_.emplace(m.id, m).second) bad("duplicate map");
    }
}
// The blocks of a level at the start of a tick, kept while nothing light
// depends on changes, and light computed from scratch around the columns read.
struct Oracle::LightSnapshot {
    std::uint64_t version{};
    std::map<BlockPos, BlockState> blocks;
    std::set<ChunkPos> loaded;
    std::int32_t top{};
    std::map<ChunkPos, test::ReferenceLight> around;
};

Oracle::~Oracle() = default;

std::uint8_t Oracle::light(DimensionId level, BlockPos pos, std::optional<gameplay::LightKind> only) {
    auto& snap = light_[static_cast<std::size_t>(level)];
    const auto chunk = contracts::chunk_of(pos);
    if (!snap || !snap->loaded.contains(chunk)) return 0;
    const auto sky = gameplay::has_skylight(bundle_, level);
    if (pos.y > snap->top) return !sky || only == gameplay::LightKind::block ? 0 : 15;
    auto it = snap->around.find(chunk);
    if (it == snap->around.end()) {
        std::set<ChunkPos> columns;
        for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz)
                if (snap->loaded.contains({chunk.x + dx, chunk.z + dz})) columns.insert({chunk.x + dx, chunk.z + dz});
        const test::MapLightWorld world(snap->blocks, snap->loaded);
        it = snap->around.try_emplace(chunk, world, columns, bundle_.shape(level).min_y, snap->top, sky).first;
    }
    if (only) return it->second.get(*only, pos);
    return std::max(it->second.get(gameplay::LightKind::block, pos), it->second.get(gameplay::LightKind::sky, pos));
}

ChunkLevel Oracle::Level::level(ChunkPos chunk) const {
    const auto it = chunks.find(chunk);
    return it == chunks.end() ? ChunkLevel::unloaded : it->second.level;
}

std::uint8_t Oracle::Level::simulation(ChunkPos chunk) const {
    const auto it = chunks.find(chunk);
    return it == chunks.end() || it->second.level == ChunkLevel::unloaded ? contracts::unloaded_level : it->second.levels.simulation;
}

bool Oracle::Level::resumed(ChunkPos chunk, Tick now) const {
    const auto it = chunks.find(chunk);
    return it != chunks.end() && now >= it->second.resumes;
}

void Oracle::start() {
    if (identities_) identities_->begin(dump());
    if (live_columns_) {
        for (auto& lv : levels_) {
            lv.access = {};
            for (const auto& [id, e] : lv.entities) lv.access.entity(e, time_);
        }
    }
    ++time_;
    appearances_.clear();
    trace_.clear();
    score_updates_.clear();
    boss_updates_.clear();
    storage_updates_.clear();
    auto& poses = batch_.emplace(weather_stream(seed_, time_)).poses;
    // Light during this tick follows the blocks as they are now, at its start.
    for (const auto level : contracts::level_order) {
        auto& lv = at(level);
        // Client/drown: a ceiling placed this tick still meets standing
        // eyes once. The following tick begins in the smaller space.
        if (contracts::has_player_rules(bundle_.rules->id) && !lv.presences.empty()) {
            ctx_->use_level(level);
            for (const auto& [key, p] : lv.presences)
                poses.sample(*ctx_, key, p.position, p.spectator);
        }
        auto& snap = light_[static_cast<std::size_t>(level)];
        if (snap && snap->version == lv.light_version) continue;
        if (!snap) snap = std::make_unique<LightSnapshot>();
        snap->version = lv.light_version;
        snap->blocks = lv.blocks;
        snap->loaded.clear();
        for (const auto& [c, info] : lv.chunks)
            if (info.level != ChunkLevel::unloaded) snap->loaded.insert(c);
        std::int32_t highest = bundle_.shape(level).min_y;
        for (const auto& [p, s] : snap->blocks) highest = std::max(highest, p.y);
        const auto shape = gameplay::light_bounds(bundle_, level);
        snap->top = std::min(shape.min_y + shape.height - 1, highest + 16);
        snap->around.clear();
    }
}

void Oracle::suspend_pearls(contracts::PlayerKey owner) {
    const auto player = players_.find(owner);
    if (player == players_.end() || !player->second.avatar) return;
    const auto origin = ctx_->dimension();
    const bool vanish = player->second.avatar->living.dead && ctx_->game_rule("enderPearlsVanishOnDeath");
    std::map<EntityId, DimensionId> owned;
    for (const auto host : contracts::level_order)
        for (const auto& [id, e] : at(host).entities)
            if (e.kind == EntityKind::ender_pearl && e.ender_pearl().thrown->owner == owner)
                owned.emplace(id, host);
    for (const auto& [id, host] : owned) {
        ctx_->use_level(host);
        auto& lv = at(host);
        auto removed = lv.entities.extract(id);
        const auto& e = removed.mapped();
        if (vanish) identities_->remove(e.uuid);
        else player->second.pearls.push_back(SavedPearl::save(e, host));
        const auto cell = contracts::block_of(e.position);
        if (!e.returns && lv.level(contracts::chunk_of(cell)) != ChunkLevel::unloaded) {
            const auto reason = vanish ? RemovalReason::despawned : RemovalReason::unloaded;
            ctx_->record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(reason), 0);
        }
    }
    ctx_->use_level(origin);
}

void Oracle::execute(const std::vector<contracts::Command>& commands) {
    if (failed_) throw std::logic_error("oracle: previous tick failed");
    if (!gameplay::executable_inputs(commands, bundle_.rules->id, bundle_.id))
        throw std::invalid_argument("oracle: unsupported command");
    if (!batch_ && time_ == UINT64_MAX) throw std::overflow_error("oracle: time exhausted");
    failed_ = true;
    if (!batch_) start();
    auto& [weather_rng, poses, ignitions, hands, root, returning] = *batch_;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto& c = commands[i];
        ctx_->use_level(c.dimension);
        ctx_->begin_root(Phase::commands, root++);
        contracts::Result<void> ticket_result;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(c.dimension)))
            ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
        else if (identities_ && !identities_->admit(c.body)) ticket_result = std::unexpected(contracts::ErrorCode::occupied);
        else if (const auto* add = std::get_if<contracts::AddTicket>(&c.body)) ticket_result = tickets_.add(*add, c.dimension, time_, bundle_.limits);
        else if (const auto* rem = std::get_if<contracts::RemoveTicket>(&c.body)) ticket_result = tickets_.remove(rem->ticket);
        else if (const auto* attack = std::get_if<contracts::PlayerAttack>(&c.body)) {
            const auto dead = gameplay::apply_attack(*ctx_, *attack, c.admission, ignitions, hands);
            if (!dead) ticket_result = std::unexpected(dead.error());
            else for (const auto& key : *dead) at(c.dimension).presences.erase(key);
        } else if (const auto* strike = std::get_if<contracts::PlayerAttackAnimal>(&c.body)) {
            ticket_result = gameplay::apply_attack_animal(*ctx_, *strike, c.admission, hands, poses);
        } else if (gameplay::avatar_input(c.body)) {
            const auto check = gameplay::detail::check_pearl_return(*ctx_, c.body, next_entity_id_);
            const auto presence = check ? gameplay::apply_avatar(*ctx_, c.body, poses, hands) :
                                          contracts::Result<contracts::PlayerPresence>(std::unexpected(check.error()));
            if (!presence) ticket_result = std::unexpected(presence.error());
            else {
                if (std::holds_alternative<contracts::PlayerPresence>(c.body) && !presence->present) {
                    returning.erase(presence->player);
                    suspend_pearls(presence->player);
                } else if (presence->present) {
                    const auto it = players_.find(presence->player);
                    if (it != players_.end() && !it->second.pearls.empty()) returning.insert(it->first);
                }
                auto destination = c.dimension;
                if (std::holds_alternative<contracts::PlayerRespawn>(c.body)) {
                    ignitions.erase(presence->player);
                    destination = ctx_->peek_player(presence->player)->avatar->dimension;
                }
                for (auto& l : levels_) l.presences.erase(presence->player);
                if (presence->present)
                    at(destination).presences[presence->player] = {presence->player, presence->position, presence->spectator, presence->held};
            }
        } else if (std::holds_alternative<contracts::LevelsStarted>(c.body)) {
            started_ = time_ - 1;
            restart_weather(weather_);
            for (auto& level : levels_)
                for (auto& entry : level.entities) restart_tipped_arrow(entry.second);
        } else if (const auto* write = std::get_if<contracts::CommandStorage>(&c.body)) {
            const auto outcome = command_store_.apply(*write);
            storage_updates_.push_back({c.admission, *write, outcome});
            if (!outcome) ticket_result = std::unexpected(outcome.error() == StorageError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* bar = std::get_if<contracts::BossMutation>(&c.body)) {
            const auto outcome = bossbars_.apply(*bar);
            boss_updates_.push_back({c.admission, *bar, outcome});
            if (!outcome) ticket_result = std::unexpected(outcome.error() == BossError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* score = std::get_if<contracts::ScoreMutation>(&c.body)) {
            const auto outcome = scoreboard_.apply(*score);
            runtime::ScoreUpdate update{c.admission, *score, outcome};
            if (const auto* op = std::get_if<contracts::ScoreMutation::Operate>(&score->write)) {
                const auto& from = op->source;
                if (const auto v = scoreboard_.get({from.holder(), from.objective()})) update.source = *v;
            }
            score_updates_.push_back(std::move(update));
            if (!outcome) ticket_result = std::unexpected(outcome.error() == ScoreError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* rule = std::get_if<contracts::SetGameRule>(&c.body)) {
            ticket_result = check_game_rule(bundle_, *rule);
            if (ticket_result) set_game_rule(bundle_, game_rules_, *rule);
        } else if (const auto* day = std::get_if<contracts::SetDayTime>(&c.body)) {
            if (day->time < 0) ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
            else day_time_ = day->time;
        } else if (const auto* choice = std::get_if<contracts::SetDefaultGameMode>(&c.body)) {
            default_game_mode_ = choice->mode;
        } else if (const auto* set = std::get_if<contracts::SetDifficulty>(&c.body)) {
            if (set->difficulty > contracts::max_difficulty) ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
            else difficulty_ = set->difficulty;
        } else if (const auto* weather = std::get_if<contracts::SetWeather>(&c.body)) {
            if (static_cast<std::uint8_t>(weather->kind) >= contracts::weather_kind_count || weather->duration < 0)
                ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
            else set_weather(weather_, *weather, weather_rng);
        } else {
            apply_command(*ctx_, c, &poses);
            if (bundle_.rules->id == contracts::portal_rules)
                gameplay::detail::sync_bed_position(*ctx_, c.body, at(c.dimension).presences);
            continue;
        }
        if (ticket_result) ctx_->record(TraceKind::command_applied, {}, c.admission, 0, 0);
        else ctx_->record(TraceKind::command_rejected, {}, c.admission, static_cast<std::uint64_t>(ticket_result.error()), 0);
    }
}

runtime::CommandPrefix Oracle::apply_command_prefix(const std::vector<contracts::Command>& commands) {
    if (commands.empty()) throw std::invalid_argument("oracle: empty command prefix");
    const auto first = batch_ ? batch_->roots : 0;
    const auto score_offset = batch_ ? score_updates_.size() : 0;
    const auto boss_offset = batch_ ? boss_updates_.size() : 0;
    const auto storage_offset = batch_ ? storage_updates_.size() : 0;
    const auto offset = batch_ ? trace_.size() : 0;
    execute(commands);
    auto result = runtime::capture_command_prefix(time_, first, std::span(trace_).subspan(offset), players_);
    result.scores.assign(score_updates_.begin() + score_offset, score_updates_.end());
    result.bossbars.assign(boss_updates_.begin() + boss_offset, boss_updates_.end());
    result.command_storage.assign(storage_updates_.begin() + storage_offset, storage_updates_.end());
    failed_ = false;
    return result;
}

void Oracle::advance(const std::vector<contracts::Command>& commands) {
    execute(commands);
    advance_weather(weather_, game_rule_value(bundle_, game_rules_, "doWeatherCycle") != 0, batch_->weather);
    bool skipped = false;
    if (bundle_.rules->id == contracts::portal_rules && !at(DimensionId::overworld).presences.empty()) {
        ctx_->use_level(DimensionId::overworld);
        skipped = gameplay::detail::finish_night(*ctx_, at(DimensionId::overworld).presences, weather_, day_time_);
    }
    sky_darken_ = sky_darken(weather_, day_time_);
    if (game_rule_value(bundle_, game_rules_, "doDaylightCycle") != 0) {
        if (day_time_ == INT64_MAX) throw std::overflow_error("oracle: day time exhausted");
        ++day_time_;
    }
    std::map<DimensionId, std::vector<Entity>> resumed;
    for (const auto key : batch_->pearl_returns) {
        auto& saved = players_.at(key).pearls;
        for (const auto& p : saved) {
            const auto pos = contracts::chunk_of(contracts::block_of(p.position));
            if (next_entity_id_ == UINT64_MAX || !tickets_.hold_pearl(pos, p.dimension, time_, bundle_.limits))
                throw std::overflow_error("oracle: pearl return exhausted");
            resumed[p.dimension].push_back(p.resume(key, {next_entity_id_++}));
        }
        saved.clear();
    }
    std::vector<gameplay::detail::PlayerTrip> forward;
    // Each level runs its phases, in level order: the scheduled ticks of its
    // loaded chunks, then its chunk stage (tickets expire and chunk levels
    // change), then the rest where chunks are loaded.
    const auto loaded = [&](DimensionId level) {
        return std::ranges::any_of(at(level).chunks, [](const auto& c) { return c.second.level != ChunkLevel::unloaded; });
    };
    for (const auto level : contracts::level_order) {
        ctx_->use_level(level);
        if (loaded(level)) {
            run_tick_list(level, TickList::block);
            run_tick_list(level, TickList::fluid);
        }
        ctx_->begin_root(Phase::chunks, 0);
        tickets_.expire(time_, level);
        apply_levels(level);
        if (auto queue = resumed.find(level); queue != resumed.end()) {
            auto& lv = at(level);
            lv.last_active = time_;
            for (const auto& e : queue->second) {
                if (!lv.entities.emplace(e.id, e).second) throw std::logic_error("oracle: duplicate pearl");
                appearances_.emplace(std::pair{level, e.id}, e);
                gameplay::detail::record_arrival(*ctx_, e);
            }
        }
        if (level == DimensionId::the_nether && !nether_arrivals_.empty()) accept_nether_arrivals();
        if (level == DimensionId::the_end && !end_arrivals_.empty()) accept_end_arrivals();
        std::vector<Presence> landing;
        for (auto& trip : forward) {
            if (trip.destination != level) continue;
            if (landing.empty()) ctx_->begin_root(Phase::chunks, 2);
            if (trip.gate && !trip.gate->search.nearest()) find_portal(level, trip.gate->search);
            at(level).last_active = time_;
            landing.push_back(gameplay::detail::land_player(*ctx_, trip, overworld_spawn_angle_));
        }
        if (!loaded(level)) continue;
        // Idle: no players and no forced chunks for too long.
        const bool active = !at(level).presences.empty() || tickets_.keeps_active(level);
        if (active) at(level).last_active = time_;
        const bool awake = level_awake(active, time_, at(level).last_active, started_);
        if (native_plains_habitat_ && level == DimensionId::overworld && time_ % 400 == 0 &&
            !at(level).presences.empty() && game_rule_value(bundle_, game_rules_, "doMobSpawning")) {
            std::vector<ChunkPos> habitat;
            const auto& lv = at(level);
            for (const auto& [pos, info] : lv.chunks)
                if (info.level != ChunkLevel::unloaded && entity_ticking(info.levels.simulation) &&
                    lv.resumed(pos, time_) && gameplay::player_near(lv.presences, pos))
                    habitat.push_back(pos);
            ctx_->begin_root(Phase::chunks, 3);
            gameplay::animal::natural_groups(*ctx_, overworld_spawn_, std::move(habitat));
        }
        if (bundle_.rules->id == contracts::portal_rules && !at(level).presences.empty()) {
            auto& lv = at(level);
            const auto minimum = bundle_.protocol == 772 ? ChunkLevel::block_ticking : ChunkLevel::entity_ticking;
            for (auto& [pos, chunk] : lv.chunks)
                if (chunk.level >= minimum && player_near(lv.presences, pos) &&
                    chunk.inhabited_time != INT64_MAX)
                    ++chunk.inhabited_time;
        }
        run_random_ticks(level);
        run_block_events(level);
        if (awake && contracts::has_player_rules(bundle_.rules->id) && !at(level).presences.empty()) {
            ctx_->begin_root(Phase::entities, 0);
            gameplay::tick_avatars(*ctx_, at(level).presences, batch_->poses, weather_.rain_visible(), skipped);
            if (bundle_.rules->id == contracts::portal_rules) {
                auto& source = at(level).presences;
                for (auto it = source.begin(); it != source.end();) {
                    const auto key = it->first;
                    auto& avatar = ctx_->player(key).avatar.value();
                    auto trip = gameplay::detail::player_portal_turn(
                        *ctx_, key, avatar, batch_->poses.get(key).pose, overworld_spawn_);
                    if (!trip && !avatar.awaiting_credits) {
                        ++it;
                        continue;
                    }
                    it = source.erase(it);
                    if (!trip) continue;
                    const auto target = trip->destination;
                    if (trip->gate) find_portal(target, trip->gate->search);
                    gameplay::detail::request_player_landing(tickets_, time_, bundle_.limits, *trip);
                    if (target == DimensionId::overworld || trip->personal) {
                        ctx_->use_level(target);
                        apply_levels(target);
                        if (!gameplay::detail::resolve_player_return(*ctx_, *trip)) {
                            ctx_->use_level(trip->destination);
                            gameplay::detail::request_player_landing(tickets_, time_, bundle_.limits, *trip);
                            apply_levels(trip->destination);
                        }
                        at(trip->destination).last_active = time_;
                        const auto p = gameplay::detail::land_player(*ctx_, *trip, overworld_spawn_angle_);
                        if (trip->destination == level) landing.push_back(p);
                        else if (!at(trip->destination).presences.emplace(key, p).second)
                            throw std::logic_error("oracle: duplicate returning player");
                        ctx_->use_level(level);
                    } else forward.push_back(*trip);
                }
            }
        }
        for (const auto& p : landing)
            if (!at(level).presences.emplace(p.player, p).second)
                throw std::logic_error("oracle: duplicate arriving player");
        if (awake) run_entities(level);
        if (awake) run_block_entities(level);
    }
    gameplay::apply_ignitions(*ctx_, batch_->ignitions);
    // The maps players hold explore once every level ran, serially like the
    // commands.
    if (!maps_.empty()) {
        ctx_->begin_root(Phase::commands, 0);
        forget_map_holders(*ctx_);
        for (const auto level : contracts::level_order) {
            if (at(level).presences.empty()) continue;
            ctx_->use_level(level);
            explore_held_maps(*ctx_);
        }
    }
    batch_.reset();
    failed_ = false;
}

void Oracle::apply_levels(DimensionId level) {
    const auto desired = tickets_.levels(level);
    std::set<contracts::ChunkKey> keys;
    for (const auto& [c, info] : at(level).chunks)
        if (info.level != ChunkLevel::unloaded) keys.insert({level, c});
    for (const auto& [c, l] : desired) keys.insert(c);
    for (const auto& key : keys) {
        auto& lv = at(key.dimension);
        const auto c = key.pos;
        const auto current = lv.level(c);
        const auto it = desired.find(key);
        auto levels = it == desired.end() ? ChunkLevels{} : it->second;
        if (it == desired.end() && lv.access.holds(c)) levels = {33, 33};
        const auto want = status_of(levels.load);
        if (const auto known = lv.chunks.find(c); known != lv.chunks.end()) known->second.levels = levels;
        if (current == want) continue;
        ctx_->use_level(key.dimension);
        const auto origin = contracts::chunk_origin(c);
        if (current == ChunkLevel::unloaded) {
            contracts::Generation generation{};
            Tick resumes{};
            if (const auto known = lv.chunks.find(c); known != lv.chunks.end()) {
                const auto next = known->second.generation.next();
                if (!next) throw std::overflow_error("oracle: chunk generation exhausted");
                generation = *next;
                // A reload: its pending ticks wait out their remaining delay.
                for (auto& list : lv.ticks)
                    for (auto& t : list)
                        if (contracts::chunk_of(t.pos) == c) t.due = reload_shift(t.due, known->second.saved_at, time_);
                resumes = time_ + reload_resume;
                // Its entities come back in the next tick.
                for (auto& [id, e] : lv.entities)
                    if (contracts::chunk_of(contracts::block_of(e.position)) == c) e.returns = time_ + gameplay::entity_return;
            } else if (level == DimensionId::overworld) {
                if (spatial_) {
                    Terrain::FluidUpdates updates;
                    const auto cells = spatial_->column(c, &updates);
                    const auto states = spatial_->palette();
                    for (const auto& update : updates) {
                        const auto type = update.state.type();
                        const Tick delay = type == BlockType::water ? 5 : 30;
                        if (time_ > UINT64_MAX - delay || lv.next_suborder == UINT64_MAX)
                            throw std::overflow_error("oracle: exhausted terrain schedule");
                        const auto target = identities_ && bundle_.rules->id == contracts::portal_rules ?
                            fluid_ticks::target(update.state) : 0;
                        const auto index = static_cast<int>(TickList::fluid);
                        lv.ticks[index].emplace_back(update.pos, type, time_ + delay, 0, lv.next_suborder++, target);
                        if (!lv.tick_index[index][{update.pos, type}].insert(target).second)
                            throw std::logic_error("oracle: duplicate aquifer update");
                    }
                    for (std::size_t i = 0; i < cells.size(); ++i) {
                        if (!cells[i]) continue;
                        const auto state = states[cells[i]];
                        const int dy = static_cast<int>(i / 256);
                        lv.blocks[{origin.x + static_cast<int>(i % 16), bundle_.world.min_y + dy,
                                   origin.z + static_cast<int>(i / 16 % 16)}] = state;
                        if (ticks_section_randomly(state)) ++lv.random_ticking[{c, dy / 16}];
                    }
                }
                if (grove_)
                    for (const auto& [p, block] : grove_->column(c))
                        lv.blocks[{origin.x + p.x, p.y, origin.z + p.z}] = block;
                for (const auto& [local, block] : decorations_)
                    lv.blocks[{origin.x + local.x, local.y, origin.z + local.z}] = block;
                if (void_platform_) {
                    for (int i = 0; i < 256; ++i) {
                        const int x = origin.x + (i & 15), z = origin.z + (i >> 4);
                        if (std::max(std::abs(x - 8), std::abs(z - 8)) > 16) continue;
                        auto state = blocks::stone();
                        if (x == 8 && z == 8) {
                            const auto id = registry::find_block(bundle_.schema.content_release, "minecraft:cobblestone").value();
                            state = BlockState::registered(registry::block(id).default_state);
                        }
                        lv.blocks[{x, bundle_.world.min_y + 3, z}] = state;
                    }
                }
                auto y = terrain_base_;
                for (const auto state : terrain_) {
                    if (!state.is_air()) {
                        for (int i = 0; i < 256; ++i)
                            lv.blocks[{origin.x + (i & 15), y, origin.z + (i >> 4)}] = state;
                        if (ticks_section_randomly(state))
                            lv.random_ticking[{c, (y - bundle_.world.min_y) >> 4}] += 256;
                    }
                    ++y;
                }
            }
            auto& arriving = lv.chunks[c];
            arriving = {generation, want, levels, 0, resumes, arriving.biomes, arriving.inhabited_time};
            ++lv.light_version;
            ctx_->record(TraceKind::chunk_loaded, origin, generation.value, static_cast<std::uint64_t>(want), 0);
        } else if (want == ChunkLevel::unloaded) {
            ctx_->record(TraceKind::chunk_unloaded, origin, lv.chunks[c].generation.value, 0, 0);
            for (auto& [id, e] : lv.entities) {
                const auto cell = contracts::block_of(e.position);
                if (contracts::chunk_of(cell) != c) continue;
                // A pending return belongs to this load. The entity is still
                // saved, so cancel its return without removing it a second time.
                if (e.returns != 0) e.returns = 0;
                else ctx_->record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(gameplay::RemovalReason::unloaded), 0);
            }
            lv.chunks[c].level = ChunkLevel::unloaded;
            lv.chunks[c].saved_at = live_columns_ ? time_ : time_ + 1;
            lv.chunks[c].resumes = 0;
            ++lv.light_version;
        } else {
            ctx_->record(TraceKind::chunk_level_changed, origin, static_cast<std::uint64_t>(current),
                         static_cast<std::uint64_t>(want), 0);
            lv.chunks[c].level = want;
        }
    }
    // Entities a reload brought back return now, by column and old id, under
    // new ids and with their tick counts starting again.
    auto& lv = at(level);
    std::vector<std::pair<ChunkPos, EntityId>> back;
    for (const auto& [id, e] : lv.entities) {
        const auto chunk = contracts::chunk_of(contracts::block_of(e.position));
        if (e.returns != 0 && e.returns <= time_ && lv.level(chunk) != ChunkLevel::unloaded) back.emplace_back(chunk, id);
    }
    std::ranges::sort(back);
    for (const auto& [chunk, old] : back) {
        auto node = lv.entities.extract(old);
        auto& e = node.mapped();
        if (next_entity_id_ == UINT64_MAX) throw std::overflow_error("oracle: entity ids exhausted");
        e.id = EntityId{next_entity_id_++};
        e.returns = 0;
        e.tick_count = 0;
        const auto cell = contracts::block_of(e.position);
        ctx_->use_level(level);
        appearances_.emplace(std::pair{level, e.id}, e);
        ctx_->record(TraceKind::entity_loaded, cell, e.id.value, old.value, gameplay::entity_payload(e));
        ctx_->record(TraceKind::entity_spawn_position, cell, contracts::double_bits(e.position.x), contracts::double_bits(e.position.y),
                     contracts::double_bits(e.position.z));
        ctx_->record(TraceKind::entity_spawn_velocity, cell, contracts::double_bits(e.velocity.x), contracts::double_bits(e.velocity.y),
                     contracts::double_bits(e.velocity.z));
        node.key() = e.id;
        lv.entities.insert(std::move(node));
    }
}

void Oracle::run_tick_list(DimensionId level, TickList list) {
    auto& lv = at(level);
    const auto l = static_cast<int>(list);
    std::vector<ScheduledTick> due;
    std::vector<ScheduledTick> rest;
    for (const auto& t : lv.ticks[l]) {
        if (t.due <= time_ && block_ticking(lv.simulation(contracts::chunk_of(t.pos))) && lv.resumed(contracts::chunk_of(t.pos), time_))
            due.push_back(t);
        else rest.push_back(t);
    }
    std::ranges::sort(due, tick_before);
    if (due.size() > bundle_.limits.max_scheduled_ticks_per_list) {
        rest.insert(rest.end(), due.begin() + bundle_.limits.max_scheduled_ticks_per_list, due.end());
        due.resize(bundle_.limits.max_scheduled_ticks_per_list);
    }
    lv.ticks[l] = std::move(rest);
    const auto phase = list == TickList::block ? Phase::block_ticks : Phase::fluid_ticks;
    // A drained block tick still counts as scheduled until it runs; a drained
    // fluid tick, or one of a block without rules of its own, does not
    // (lava_flow, leaves_decay). A tick scheduled for the same block while
    // the drained one waits is pending on its own and stays so.
    for (const auto& t : due) {
        auto entry = lv.tick_index[l].find({t.pos, t.block});
        if (entry == lv.tick_index[l].end() || !entry->second.erase(t.registry_target))
            throw std::logic_error("oracle: missing scheduled target");
        if (entry->second.empty()) lv.tick_index[l].erase(entry);
        if (list == TickList::block && t.block != BlockType::other) lv.drained.insert({t.pos, t.block});
    }
    for (std::size_t i = 0; i < due.size(); ++i) {
        if (list == TickList::block) lv.drained.erase({due[i].pos, due[i].block});
        ctx_->begin_root(phase, i);
        run_scheduled_tick(*ctx_, list, due[i]);
    }
}

void Oracle::run_random_ticks(DimensionId level) {
    if (game_rule_value(bundle_, game_rules_, "randomTickSpeed") <= 0) return;
    const auto& shape = bundle_.shape(level);
    auto& lv = at(level);
    std::vector<ChunkPos> ticking;
    for (const auto& [chunk, info] : lv.chunks)
        if (info.level != ChunkLevel::unloaded && random_ticks_run(bundle_.rules->random_ticks, info.levels.simulation, chunk, lv.presences))
            ticking.push_back(chunk);
    std::uint64_t index = 0;
    for (const auto chunk : gameplay::random_tick_order(std::move(ticking))) {
        ctx_->begin_root(Phase::random_ticks, index++);
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({level, chunk}, r->random_columns);
#endif
        gameplay::run_random_ticks(*ctx_, chunk, shape.sections());
    }
}

void Oracle::run_block_events(DimensionId level) {
    auto& lv = at(level);
    std::deque<BlockEvent> deferred;
    std::uint64_t processed = 0;
    while (!lv.events.empty()) {
        const auto e = lv.events.front();
        lv.events.pop_front();
        if (!block_ticking(lv.simulation(contracts::chunk_of(e.pos)))) {
            deferred.push_back(e); // Stays pending; its place among deferred events is kept.
            continue;
        }
        lv.pending_events.erase(e);
        if (processed >= bundle_.limits.max_block_events_per_tick)
            throw std::runtime_error("oracle: block event capacity exceeded");
        ctx_->begin_root(Phase::block_events, processed++);
        run_block_event(*ctx_, e);
    }
    lv.events = std::move(deferred);
}

void Oracle::run_entities(DimensionId level) {
    auto& lv = at(level);
    std::vector<EntityId> ids;
    for (const auto& [id, e] : lv.entities) {
        const auto chunk = contracts::chunk_of(contracts::block_of(e.position));
        if (e.returns == 0 && entity_ticking(lv.simulation(chunk)) && lv.resumed(chunk, time_)) ids.push_back(id);
    }
    std::uint64_t slot{};
    bool return_ready = false;
    for (const auto id : ids) {
        const gameplay::detail::EntityTurn turn{slot++, started_};
        ctx_->begin_root(Phase::entities, id.value);
        auto it = lv.entities.find(id);
        if (it == lv.entities.end() || !gameplay::detail::transferring_item(*ctx_, it->second)) {
            gameplay::detail::run_entity_turn(*ctx_, id, turn);
            continue;
        }
        const auto origin = contracts::block_of(it->second.position);
        if (it->second.item().portal.pending && end_arrivals_.empty())
            gameplay::detail::request_end_platform(tickets_, time_, bundle_.limits);
        ctx_->record(TraceKind::entity_removed, origin, id.value,
                     static_cast<std::uint64_t>(RemovalReason::changed_dimension), 0);
        auto node = lv.entities.extract(it);
        const bool via_nether = node.mapped().item().portal.nether_entry.has_value();
        if (node.mapped().item().portal.pending) {
            end_arrivals_.push_back(std::move(node.mapped()));
            continue;
        }
        std::optional<gameplay::detail::NetherTrip> trip;
        if (via_nether) {
            trip = gameplay::detail::plan_trip(*ctx_, node.mapped());
            const auto dest = level == DimensionId::overworld ? DimensionId::the_nether : DimensionId::overworld;
            find_portal(dest, trip->search);
            gameplay::detail::request_gate_column(tickets_, time_, bundle_.limits, dest, trip->search);
            if (dest == DimensionId::the_nether) {
                nether_arrivals_.emplace_back(std::move(node.mapped()), *trip);
                continue;
            }
        }
        constexpr auto target = DimensionId::overworld;
        auto& landing = at(target);
        ctx_->use_level(target);
        if (trip) {
            apply_levels(target);
            landing.last_active = time_;
            gameplay::detail::finish_trip(*ctx_, node.mapped(), *trip);
        } else if (!return_ready) {
            gameplay::detail::request_return_column(tickets_, time_, bundle_.limits, overworld_spawn_);
            apply_levels(target);
            landing.last_active = time_;
            return_ready = true;
        }
        if (!trip) gameplay::detail::return_arrival(*ctx_, node.mapped(), overworld_spawn_, overworld_spawn_angle_);
        const auto arrival = landing.entities.insert(std::move(node));
        if (!arrival.inserted) throw std::logic_error("oracle: duplicate return");
        const auto& entity = arrival.position->second;
        appearances_.emplace(std::pair{target, id}, entity);
        gameplay::detail::record_arrival(*ctx_, entity);
        ctx_->use_level(level);
    }
}

void Oracle::find_portal(DimensionId level, gameplay::detail::PortalSearch& search) {
    // The reference level already contains the saved columns. Examine
    // the relevant range of its ordered block map without changing it.
    const auto& cells = at(level).blocks;
    const auto x = search.target().x, radius = search.radius();
    for (auto it = cells.lower_bound({x - radius, INT32_MIN, INT32_MIN}); it != cells.end() && it->first.x <= x + radius; ++it)
        if (gameplay::detail::is_nether_portal(it->second)) search.consider(it->first);
}

void Oracle::accept_nether_arrivals() {
    constexpr auto target = DimensionId::the_nether;
    auto& world = at(target);
    world.last_active = time_;
    ctx_->begin_root(Phase::chunks, 1);
    for (auto& [traveller, trip] : nether_arrivals_) {
        if (!trip.search.nearest()) find_portal(target, trip.search);
        gameplay::detail::finish_trip(*ctx_, traveller, trip);
        const auto id = traveller.id;
        const auto [it, inserted] = world.entities.emplace(id, std::move(traveller));
        if (!inserted) throw std::logic_error("oracle: duplicate Nether traveller");
        appearances_.emplace(std::pair{target, id}, it->second);
        gameplay::detail::record_arrival(*ctx_, it->second);
    }
    nether_arrivals_.clear();
}

void Oracle::accept_end_arrivals() {
    constexpr auto target = DimensionId::the_end;
    auto& world = at(target);
    world.last_active = time_;
    ctx_->begin_root(Phase::chunks, 1);
    gameplay::detail::place_end_platform(*ctx_);
    for (auto& traveller : end_arrivals_) {
        gameplay::detail::end_arrival(traveller);
        const auto id = traveller.id;
        const auto [it, inserted] = world.entities.emplace(id, std::move(traveller));
        if (!inserted) throw std::logic_error("oracle: duplicate traveller");
        appearances_.emplace(std::pair{target, id}, it->second);
        gameplay::detail::record_arrival(*ctx_, it->second);
    }
    end_arrivals_.clear();
}

void Oracle::run_block_entities(DimensionId level) {
    auto& lv = at(level);
    std::vector<std::pair<std::uint64_t, BlockPos>> order;
    for (const auto& [pos, be] : lv.block_entities)
        if (block_ticking(lv.simulation(contracts::chunk_of(pos))) && lv.resumed(contracts::chunk_of(pos), time_))
            order.push_back({be.order, pos});
    std::ranges::sort(order);
    for (const auto& [o, pos] : order) {
        ctx_->begin_root(Phase::block_entities, o);
        run_block_entity(*ctx_, pos);
    }
}

WorldDump Oracle::dump() const {
    WorldDump d;
    d.time = time_;
    d.next_entity_id = next_entity_id_;
    if (identities_) d.entity_namespace = identities_->world_namespace();
    d.started = started_;
    d.game_rules = game_rules_;
    d.scores = ScoreSnapshot(scoreboard_.image());
    d.bossbars = BossSnapshot(bossbars_.image());
    d.command_storage = StorageSnapshot(command_store_.image());
    d.day_time = day_time_;
    d.difficulty = difficulty_;
    d.default_game_mode = default_game_mode_;
    d.weather = weather_;
    d.sequence_settings = sequence_settings_;
    for (const auto level : contracts::level_order) {
        const auto& lv = levels_[static_cast<std::size_t>(level)];
        if (lv.chunks.empty() && lv.presences.empty() && !lv.last_active && lv.sequences.empty()) continue;
        auto& l = d.level(level);
        l.next_suborder = lv.next_suborder;
        l.next_block_entity_order = lv.next_block_entity_order;
        l.last_active = lv.last_active;
        l.random = lv.random.state();
        l.random_tick = lv.random_tick;
        for (const auto& [id, sequence] : lv.sequences) l.sequences.emplace_back(id, sequence);
        for (const auto& [key, p] : lv.presences) l.presences.push_back(p);
        for (const auto& [c, info] : lv.chunks)
            l.chunks.push_back({c, info.generation.value, info.level,
                                info.level == ChunkLevel::unloaded ? contracts::unloaded_level : info.levels.load,
                                info.level == ChunkLevel::unloaded ? contracts::unloaded_level : info.levels.simulation,
                                info.level == ChunkLevel::unloaded ? info.saved_at : 0, info.resumes > time_ ? info.resumes : 0,
                                info.biomes, info.inhabited_time});
        for (const auto& [p, s] : lv.blocks) l.blocks.push_back({p, s.raw()});
        for (const auto& [p, be] : lv.block_entities) l.block_entities.push_back({p, be});
        for (const auto& [id, e] : lv.entities) l.entities.push_back(e);
        for (int t = 0; t < 2; ++t)
            for (const auto& tick : lv.ticks[t]) l.ticks.push_back({static_cast<TickList>(t), tick});
        l.block_events.assign(lv.events.begin(), lv.events.end());
        for (const auto& [c, column] : lv.turn_offs) l.turn_offs.insert(l.turn_offs.end(), column.begin(), column.end());
    }
    d.tickets = tickets_.list();
    for (const auto& [key, inv] : players_) d.players.push_back(inv);
    d.last_map_id = last_map_id_;
    for (const auto& [id, map] : maps_) d.maps.push_back(map);
    canonicalize(d);
    return d;
}

} // namespace circuit::oracle
