// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <set>
#include "../../src/gameplay/generated_column.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/wall_mount.hpp"
#include "../../src/gameplay/village_site.hpp"
#include "../../src/runtime/block_program_state.hpp"
#include "../../src/gameplay/player_section.hpp"
#include "../../src/gameplay/end_arena.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/avatars.hpp>
#include "../../src/gameplay/entity_turn.hpp"
#include "../../src/gameplay/fishing.hpp"
#include "../../src/gameplay/arrow_clock.hpp"
#include "../../src/gameplay/passive_spawn.hpp"
#include "../../src/gameplay/fish_population.hpp"
#include "../../src/gameplay/monster_spawn.hpp"
#include "../../src/gameplay/effect_commands.hpp"
#include "../../src/gameplay/raid.hpp"
#include "../../src/gameplay/storm.hpp"
#include "oracle.hpp"
#include <circuit/gameplay/structure_window.hpp>
#include <circuit/gameplay/biome_zoom.hpp>
#include <circuit/runtime/biome_seed.hpp>
#include "../../src/gameplay/pearl_resume.hpp"
#include "../../src/gameplay/item_travel.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include "../../src/gameplay/rider_stack.hpp"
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
#include <bit>
#include <cmath>
#include <format>
#include <iostream>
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

    bool has_spawn_costs() const noexcept override { return o_.has_spawn_costs(dimension()); }
    const gameplay::BiomePopulation* biome_population(std::string_view biome) const noexcept override {
        return o_.biome_population(dimension(), biome);
    }
    const BiomePopulation::Pool* structure_population(
        BlockPos pos, BiomePopulation::Category category) override {
        const auto* source = o_.structure_program(dimension());
        const auto& here = o_.at(dimension());
        const auto cell = contracts::chunk_of(pos);
        if (!source || here.level(cell) == ChunkLevel::unloaded) return nullptr;
        const auto it = here.chunks.find(cell);
        if (it == here.chunks.end()) return nullptr;
        return source->saved_population(it->second.structures, pos, category,
            [&](ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto found = here.chunks.find(origin);
                if (found != here.chunks.end()) return &found->second.structures;
                const auto pending = here.pending_structures.find(origin);
                return pending == here.pending_structures.end() ? nullptr : &pending->second.structures();
            }, source->population_needs_floor() && category == gameplay::BiomePopulation::Category::monster &&
               pos.y > INT32_MIN ? block({pos.x,pos.y-1,pos.z}) : gameplay::BlockState{});
    }
    std::optional<BlockPos> dolphin_site(BlockPos pos) const override {
        const auto* source = o_.structure_program(dimension());
        const auto& here = o_.at(dimension());
        if (!source) return {};
        return source->dolphin_site(pos,
            [&](ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto found = here.chunks.find(origin);
                if (found != here.chunks.end()) return &found->second.structures;
                const auto pending = here.pending_structures.find(origin);
                return pending == here.pending_structures.end() ? nullptr : &pending->second.structures();
            });
    }
    std::optional<gameplay::MapTarget> map_target(BlockPos pos, std::span<const std::string> names, bool unused) const override {
        const auto* source = o_.structure_program(dimension());
        const auto& here = o_.at(dimension());
        if (!source) return {};
        return source->map_target(pos, names, unused,
            [&](ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto found = here.chunks.find(origin);
                if (found != here.chunks.end()) return &found->second.structures;
                const auto pending = here.pending_structures.find(origin);
                return pending == here.pending_structures.end() ? nullptr : &pending->second.structures();
            });
    }
    bool claim_map_target(const gameplay::MapTarget& target) override {
        const auto* source = o_.structure_program(dimension());
        if (!source) return false;
        auto& here = lv();
        const auto found = here.chunks.find(target.origin);
        if (found == here.chunks.end())
            return source->claim_pending(bundle(), target, here.pending_structures, here.pending_bytes);
        auto next = found->second.structures.claim(bundle(), target);
        if (!next) return false;
        found->second.structures = std::move(*next);
        return true;
    }
    std::optional<BlockPos> eye_site(BlockPos pos) const override {
        const auto* source = o_.structure_program(dimension());
        const auto& here = o_.at(dimension());
        if (!source) return {};
        return source->eye_site(pos,
            [&](ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto found = here.chunks.find(origin);
                if (found != here.chunks.end()) return &found->second.structures;
                const auto pending = here.pending_structures.find(origin);
                return pending == here.pending_structures.end() ? nullptr : &pending->second.structures();
            });
    }
    bool black_cat_site(BlockPos pos) const noexcept override {
        const auto* source = o_.structure_program(dimension());
        const auto& here = o_.at(dimension());
        const auto cell = contracts::chunk_of(pos);
        if (!source || here.level(cell) == ChunkLevel::unloaded) return false;
        const auto it = here.chunks.find(cell);
        return it != here.chunks.end() && source->black_cat_site(it->second.structures, pos);
    }
    const gameplay::BiomeWeather* overworld_weather(std::string_view biome) const noexcept override {
        return o_.overworld_weather(biome);
    }
    std::int32_t overworld_sea_level() const noexcept override { return o_.overworld_sea_level(); }
    const gameplay::WorldGenerator* generator() const noexcept override { return o_.generator_.get(); }
    const gameplay::EntityLoader* entity_loader() const noexcept override { return o_.load_entity_ ? &o_.load_entity_ : nullptr; }
    bool can_claim(entity::Uuid uuid) const override { return o_.identities_ && o_.identities_->can_claim(uuid); }
    std::optional<bool> known_player(entity::Uuid uuid) const override { return o_.identities_ ? o_.identities_->known_player(uuid) : std::nullopt; }
    bool can_refer(const Entity& e) const override { return o_.identities_ && o_.identities_->can_refer(e); }
    EntityId claim_entity(const Entity& prototype) override {
        o_.identities_->claim(prototype.uuid);
        const auto id = enter_entity(prototype, true);
        born(id);
        return id;
    }
    const gameplay::TemplateHost* template_host() const noexcept override { return o_.template_host_.get(); }
    contracts::editor::TemplateLibrary* templates() noexcept override { return &o_.templates_; }
    void state_refused(const std::string& why) override {
        // A command that no test meant to be undone must not go unnoticed.
        std::cerr << "oracle: undone: " << why << '\n';
        o_.block_effects_.refuse(why);
    }
    void structure_saved(const std::string& name, contracts::editor::TemplateHandle value) override {
        o_.block_effects_.structures.push_back({name, std::move(value)});
    }
    std::string_view biome_at(BlockPos pos) const override {
        return o_.biome_at(dimension(), pos);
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
    [[nodiscard]] std::int64_t inhabited_time(ChunkPos pos) const override {
        const auto& columns = o_.at(dimension()).chunks;
        const auto found = columns.find(pos);
        return found != columns.end() ? found->second.inhabited_time : 0;
    }
    [[nodiscard]] bool spawn_light_ready(ChunkPos pos) const override;
    bool player_near(ChunkPos chunk) override { return gameplay::player_near(lv().presences, chunk); }
    std::optional<gameplay::Presence> nearest_player(contracts::Vec3 at, double range) override {
        return gameplay::nearest_player(lv().presences, at, range);
    }
    std::optional<gameplay::Presence> presence_of(contracts::PlayerKey player) override {
        const auto it = lv().presences.find(player);
        return it == lv().presences.end() ? std::nullopt : std::optional(it->second);
    }
    bool final_ids() const noexcept override { return true; }
    bool hold_gateway(ChunkPos pos) override {
        if (!gameplay::detail::request_gateway_column(o_.tickets_, o_.time_, o_.bundle_.limits, pos, dimension()))
            return false;
        lv().last_active = o_.time_;
        o_.apply_levels(dimension());
        return chunk_generation(pos).has_value();
    }
    bool hold_drops(ChunkPos pos) override {
        if (chunk_generation(pos)) return true;
        if (!gameplay::detail::boats::hold_column(o_.tickets_, pos, dimension(), o_.time_, o_.bundle_.limits)) return false;
        lv().last_active = o_.time_;
        o_.set_column_levels(dimension(), pos, {33, 33}, false);
        return true;
    }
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
    bool command_blocks() const override { return o_.command_blocks_; }
    bool force_game_mode() const override { return o_.forced_modes_; }
    contracts::HostRules host_rules() const override { return o_.host_rules_; }
    contracts::ChunkPos world_spawn_column() const override { return contracts::chunk_of(o_.shared_spawn()); }
    contracts::BorderEdges border() const override { return bundle().rules->id == contracts::portal_rules ? contracts::edges(o_.border_, dimension()) : contracts::BorderEdges{}; }
    const contracts::WorldBorder& world_border() const override { return o_.border_; }
    runtime::detail::BlockProgramState command_program() {
        return {*this, o_.interpreter_, o_.game_rules_, o_.day_time_, o_.weather_,
            o_.batch_->weather, o_.difficulty_, o_.default_game_mode_, o_.world_spawn_, o_.border_, o_.scoreboard_, o_.command_store_,
            o_.placement_budget_, o_.store_number_, o_.score_updates_, o_.storage_updates_, o_.placement_updates_,
            o_.tickets_, [](contracts::DimensionId) {}, o_.bossbars_, o_.boss_updates_, o_.block_effects_, o_.function_budget_, o_.batch_->poses, o_.batch_->hands};
    }
    gameplay::command_cell::Reply run_command_block(BlockPos pos, const contracts::CommandMemory& memory, EntityId vehicle) override {
        return command_program().run(pos, memory, vehicle);
    }
    Sky sky() override { return {o_.day_time_, o_.sky_darken_, o_.weather_.rain_visible(), o_.weather_.thunder_visible()}; }
    std::int32_t game_rule(std::string_view name) override { return game_rule_value(o_.bundle_, o_.game_rules_, name); }
    const gameplay::score_events::Roster* score_players() const noexcept override { return &o_.players_; }
    void report_score(gameplay::ScoreNotice change) override {
        const auto preceding = o_.score_updates_.size() + o_.boss_updates_.size() +
                               o_.storage_updates_.size() + o_.placement_updates_.size();
        o_.score_releases_.emplace_back(preceding, entity::Uuid{}, std::move(change));
    }
    gameplay::Scoreboard* active_scores() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &o_.scoreboard_ : nullptr;
    }
    bool runs_entities(ChunkPos chunk) override {
        return lv().level(chunk) != ChunkLevel::unloaded && entity_ticking(lv().simulation(chunk)) &&
               lv().resumed(chunk, o_.time_);
    }
    gameplay::RaidState* raid_state() override { return &o_.raids_; }
    std::optional<contracts::Generation> chunk_generation(ChunkPos chunk) override {
        if (lv().level(chunk) == ChunkLevel::unloaded) return std::nullopt;
        return lv().chunks.at(chunk).generation;
    }

    bool placement_columns(std::span<const ChunkPos> columns, PlacementPass pass, StructureWindow& window) override {
        if (phase_ != Phase::commands || bundle().rules->id != contracts::portal_rules ||
            columns.size() > contracts::StoredPlacement::max_cells) return false;
        if (pass == PlacementPass::check) {
            if (o_.time_ > UINT64_MAX - 30) return false;
            for (auto c : columns) {
                const auto existing = lv().chunks.find(c);
                if (existing != lv().chunks.end() &&
                    (existing->second.level != ChunkLevel::unloaded || !existing->second.generation.next())) return false;
            }
            return window.prepare(bundle(), dimension(), columns, o_.structure_program(dimension()),
                                  lv().pending_structures, lv().pending_bytes,
                                  [&](ChunkPos pos) -> std::optional<ColumnStructures> {
                if (const auto it = lv().chunks.find(pos); it != lv().chunks.end()) return it->second.structures;
                return {};
            });
        }
        const auto levels = pass == PlacementPass::enter ? ChunkLevels{33, 33} : ChunkLevels{};
        for (auto c : columns)
            o_.set_column_levels(dimension(), c, levels, true, pass == PlacementPass::enter ? window.find(c) : nullptr);
        return true;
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

    std::vector<BlockPos> editor_cells(BlockPos low, BlockPos high) override {
        std::vector<BlockPos> out;
        for (const auto& [p, block] : lv().block_entities) {
            if (!block.editor || lv().level(contracts::chunk_of(p)) == ChunkLevel::unloaded) continue;
            if (p.x < low.x || p.y < low.y || p.z < low.z || p.x > high.x || p.y > high.y || p.z > high.z) continue;
            out.push_back(p);
        }
        std::ranges::sort(out);
        return out;
    }
    std::vector<BlockPos> vibration_listeners(BlockPos at) override {
        std::vector<BlockPos> out;
        for (const auto& [p, block] : lv().block_entities) {
            if ((!block.sensor && !block.shrieker && !block.catalyst) || lv().level(contracts::chunk_of(p)) == ChunkLevel::unloaded) continue;
            if (std::abs(std::int64_t(p.x) - at.x) <= 16 && std::abs(std::int64_t(p.y) - at.y) <= 16 &&
                std::abs(std::int64_t(p.z) - at.z) <= 16) out.push_back(p);
        }
        std::ranges::sort(out);
        return out;
    }
    const BlockEntity* peek_block_entity(BlockPos pos) override { return find_block_entity(pos); }
    BlockEntity* block_entity(BlockPos pos) override { return find_block_entity(pos); }
    bool available_block_entity_order(std::uint64_t count = 1) const noexcept override {
        return count <= UINT64_MAX - o_.at(dimension()).next_block_entity_order;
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
    std::vector<EntityId> warden_listeners(BlockPos low, BlockPos high) override {
        auto ids = entities_in_cells(low, high);
        std::erase_if(ids, [&](EntityId id) { return lv().entities.at(id).kind != gameplay::EntityKind::warden; });
        return ids;
    }
    const Entity* peek_entity(EntityId id) override { return find_entity(id); }
    EntityId vehicle_of(EntityId passenger) override {
        if (passenger.value)
            for (const auto& [id, e] : lv().entities) {
                if (e.jockey() == passenger || gameplay::detail::stacks::aboard(e, passenger)) return id;
                if (e.is_vehicle())
                    for (const auto& seat : e.vehicle_ride().read().seats)
                        if (seat.creature == passenger) return id;
            }
        return {};
    }
    EntityId fishing_line(contracts::PlayerKey owner) override {
        for (const auto& [id, e] : lv().entities)
            if (e.kind == gameplay::EntityKind::fishing_bobber && e.fishing().owner == owner) return id;
        return {};
    }
    EntityId shooter_id(circuit::entity::Uuid owner) override {
        for (const auto& [id, e] : lv().entities)
            if (gameplay::indexed_actor(e) && e.uuid == owner) return id;
        return {};
    }
    Entity* entity(EntityId id) override {
        auto* e = find_entity(id);
        if (e) touching(*e);
        return e;
    }
    bool can_spawn_linked(unsigned count) const override {
        return o_.identities_ && o_.identities_->can_birth({o_.next_entity_id_}, count);
    }
    bool can_transfer(unsigned count) const override {
        return o_.identities_ && count <= UINT64_MAX - o_.next_entity_id_;
    }
    void park_entity(EntityId id) override {
        gameplay::detail::boats::removed(*this, id);
        lv().entities.erase(id);
    }
    EntityId resume_entity(const Entity& prototype) override { return enter_entity(prototype, true); }
    EntityId spawn_entity(const Entity& prototype) override {
        const auto id = enter_entity(prototype, false);
        born(id);
        return id;
    }
    EntityId enter_entity(const Entity& prototype, bool returning) {
        // Entity ids are counted over all levels.
        if (o_.next_entity_id_ == UINT64_MAX) throw std::overflow_error("oracle: entity ids exhausted");
        const EntityId id{o_.next_entity_id_};
        auto e = prototype;
        e.assign_spawn_id(id);
        gameplay::detail::order_mob(lv().presences, lv().section_occupants(), e, e.position, true);
        if (o_.identities_ && !returning) e.uuid = o_.identities_->birth(id);
        o_.appearances_.emplace(std::pair{dimension(), id}, e);
        ++o_.next_entity_id_;
        lv().entities[id] = e;
        return id;
    }
    void relocate_entity(EntityId id, contracts::Vec3 position) override {
        if (lv().level(contracts::chunk_of(contracts::block_of(position))) == ChunkLevel::unloaded)
            throw std::logic_error("oracle: relocation into an unloaded chunk");
        auto& e = lv().entities.at(id);
        touching(e);
        position.y = gameplay::entity_height(world(), position.y, e.rocket_ascent());
        gameplay::detail::order_mob(lv().presences, lv().section_occupants(), e, position);
        const auto section = [](contracts::Vec3 p) {
            return std::tuple{std::floor(p.x / 16), std::floor(p.y / 16), std::floor(p.z / 16)};
        };
        if (o_.bundle_.rules->id == contracts::portal_rules && section(e.position) != section(position))
            e.place = {o_.next_entity_id_ - 1, o_.time_, o_.section_changes_++};
        e.position = position;
    }
    void remove_entity(EntityId id) override {
        gameplay::detail::walls::removed(*this, id);
        gameplay::detail::boats::removed(*this, id);
        auto node = lv().entities.extract(id);
        if (node) o_.release_identity(node.mapped().uuid);
    }

    // Serial: every phase may use them (the engine's other phases only in the
    // region holding the level's random, which runs its roots in this order).
    const PlayerInventory* peek_player(contracts::PlayerKey player) override {
        const auto it = o_.players_.find(player);
        return it == o_.players_.end() ? nullptr : &it->second;
    }
    PlayerInventory& player(contracts::PlayerKey player) override {
        touching(player, peek_player(player));
        auto [it, fresh] = o_.players_.try_emplace(player);
        if (fresh) it->second.player = player;
        return it->second;
    }
    const MapData* peek_map(std::int32_t id) override {
        const auto it = o_.maps_.find(id);
        return it == o_.maps_.end() ? nullptr : &it->second;
    }
    void track_frame(std::int32_t id, gameplay::MapFrame frame, bool remove) override {
        const auto it = o_.maps_.find(id);
        if (it != o_.maps_.end() && it->second.dimension == dimension())
            it->second.track_frame(frame, remove);
    }
    MapData* map(std::int32_t id) override {
        if (phase_ != Phase::commands) throw std::logic_error("oracle: maps outside the command phase");
        const auto it = o_.maps_.find(id);
        return it == o_.maps_.end() ? nullptr : &it->second;
    }
    std::vector<std::int32_t> held_maps() override {
        if (phase_ != Phase::commands) throw std::logic_error("oracle: maps outside the command phase");
        std::vector<std::int32_t> ids;
        for (const auto& [id, m] : o_.maps_)
            if (!m.holders.empty()) ids.push_back(id);
        return ids;
    }
    gameplay::player::Stance player_pose(contracts::PlayerKey key) const override {
        return o_.batch_ ? o_.batch_->poses.get(key).pose.id() : gameplay::player::Stance{};
    }
    std::optional<std::uint8_t> raised_shield(contracts::PlayerKey key) const override {
        return o_.batch_ ? o_.batch_->poses.get(key).guard : std::nullopt;
    }
    void disable_guard(contracts::PlayerKey key) override {
        if (o_.batch_) o_.batch_->poses.disable_guard(key);
    }
    Renamed transfer_entity(EntityId id, contracts::DimensionId to, contracts::Vec3 at) override {
        return o_.transfer(dimension(), id, to, at);
    }
    bool transport_player(const contracts::PlayerTransport& move, contracts::DimensionId target) override {
        if (!o_.batch_ || o_.block_effects_.transports.size() >= 4096 ||
            !contracts::valid_dimension(static_cast<std::uint8_t>(target))) return false;
        const auto* inv = peek_player(move.player);
        if (!inv || !inv->avatar) return false;
        const auto source = inv->avatar->dimension;
        auto& prior = o_.at(source).presences;
        auto& level = o_.at(target);
        if (!prior.contains(move.player) || (source != target && level.presences.contains(move.player))) return false;
        auto moved = prior.at(move.player);
        const auto from = moved.position;
        const auto active = dimension();
        use_level(source);
        const bool ok = gameplay::apply_transport(*this, move, target, o_.batch_->poses, o_.batch_->hands);
        use_level(active);
        if (!ok) return false;
        if (move.mode == contracts::PlayerTransport::Mode::teleport) {
            if (source != target) prior.erase(move.player);
            moved.position = move.position;
            gameplay::detail::update_presence(level.presences, level.section_occupants(),
                                              level.presences[move.player], moved, source != target);
            level.last_active = now();
        }
        o_.block_effects_.transports.push_back({move, from, source, target});
        return true;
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
        gameplay::detail::update_presence(lv().presences, lv().section_occupants(), lv().presences[key], moved, *from != destination);
        lv().last_active = now();
        gameplay::detail::arrive_by_pearl(*this, key, to, id);
        return true;
    }
    void spectator_status(contracts::PlayerKey key, bool spectator) override {
        lv().presences.at(key).spectator = spectator;
    }
    void relocate_player(contracts::PlayerKey key, contracts::Vec3 to) override {
        if (auto it = lv().presences.find(key); it != lv().presences.end())
            gameplay::detail::move_presence(lv().presences, lv().section_occupants(), it->second, to);
    }
    void remove_dead_player(contracts::PlayerKey key) override {
        lv().presences.erase(key);
        if (o_.batch_) {
            o_.batch_->poses.forget(key);
            o_.batch_->hands.erase(key);
            o_.batch_->ignitions.erase(key);
        }
    }
    std::uint64_t end_seed() const noexcept override { return o_.seed_; }
    gameplay::EndFight* end_fight(bool initialize = false) override {
        if (dimension() != contracts::DimensionId::the_end || bundle().rules->id != contracts::portal_rules)
            return nullptr;
        if (initialize && !o_.end_fight_)
            o_.end_fight_ = gameplay::EndFight::initial(std::bit_cast<std::int64_t>(o_.seed_));
        return o_.end_fight_ ? &*o_.end_fight_ : nullptr;
    }
    std::vector<gameplay::Presence> presences() override {
        std::vector<gameplay::Presence> out;
        for (const auto& [key, p] : lv().presences) out.push_back(p);
        return out;
    }
    std::vector<BlockPos> lightning_rods(ChunkPos low, ChunkPos high) const override {
        std::vector<BlockPos> rods;
        const auto& level = o_.at(dimension());
        for (const auto& [pos, state] : level.blocks) {
            if (!gameplay::detail::lightning_rod(state)) continue;
            const auto at = contracts::chunk_of(pos);
            if (at.x >= low.x && at.x <= high.x && at.z >= low.z && at.z <= high.z &&
                level.level(at) != ChunkLevel::unloaded) rods.push_back(pos);
        }
        return rods;
    }
    std::vector<BlockPos> village_sites(ChunkPos low, ChunkPos high) const override {
        std::vector<BlockPos> sites;
        const auto& level = o_.at(dimension());
        for (const auto& [pos, state] : level.blocks) {
            if (!gameplay::detail::village::point_of_interest(state)) continue;
            const auto at = contracts::chunk_of(pos);
            if (at.x >= low.x && at.x <= high.x && at.z >= low.z && at.z <= high.z &&
                level.level(at) != ChunkLevel::unloaded) sites.push_back(pos);
        }
        return sites;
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

    void attach_equipment(contracts::DispensedEquipment worn) override {
        o_.fitted_.emplace(o_.trace_.back().key, std::move(worn));
    }
    void attach_loot(contracts::ItemStack item) override {
        o_.granted_.emplace(o_.trace_.back().key, std::move(item));
    }
    void observe_criterion(gameplay::Criterion fact) override { o_.criteria_.push_back(std::move(fact)); }
    void cart_path(contracts::EntityId id, std::vector<gameplay::CartStep> path) override {
        o_.cart_paths_.insert_or_assign(std::pair{dimension(), id}, std::move(path));
    }
    void attach_protection(gameplay::food::Protection activation) override {
        o_.protections_.emplace(o_.trace_.back().key, std::move(activation));
    }

    std::uint32_t record(TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        const auto seq = seq_++;
        // The command phase precedes every level's phases (OrderKey).
        const auto level = phase_ == Phase::commands ? std::uint8_t{0} : static_cast<std::uint8_t>(phase_level_);
        o_.trace_.push_back({{o_.time_, phase_, root_, seq, level}, kind, pos, a, b, c, dimension()});
        return seq;
    }

    // One set for the whole server; before v15 one for each dimension.
    DimensionId sequence_dimension() const {
        return bundle().rules->id == contracts::portal_rules ? DimensionId::overworld : dimension();
    }
    std::optional<gameplay::RandomSequence>
    preview_random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) const override {
        const auto& streams = o_.at(sequence_dimension()).sequences;
        if (const auto it = streams.find(id); it != streams.end()) return it->second;
        return gameplay::RandomSequence::create(o_.sequence_seed_, hash, o_.sequence_settings_);
    }
    std::optional<gameplay::ColumnBiomes> column_biomes(ChunkPos pos) const override {
        const auto& chunks = o_.at(dimension()).chunks;
        const auto it = chunks.find(pos);
        if (it == chunks.end() || it->second.level == ChunkLevel::unloaded) return {};
        if (it->second.biomes) return it->second.biomes;
        if (o_.native_plains_habitat_ && !o_.spatial_ && dimension() == DimensionId::overworld) return {};
        std::vector<std::string> palette;
        gameplay::BiomeField::Cells cells;
        if (const auto* terrain = o_.spatial_ ? o_.spatial_->select(dimension()) : nullptr; terrain && terrain->biomes()) {
            const auto names = terrain->biomes()->palette();
            palette.assign(names.begin(), names.end());
            cells = terrain->biomes()->column(pos);
        } else palette = {dimension() == DimensionId::overworld ? o_.flat_biome_
                          : dimension() == DimensionId::the_nether ? "minecraft:nether_wastes" : "minecraft:the_end"};
        auto made = gameplay::ColumnBiomes::collect(dimension(), palette, cells);
        if (!made) return {};
        return *made;
    }
    void replace_biomes(ChunkPos pos, gameplay::ColumnBiomes biomes) override { lv().chunks.at(pos).biomes = std::move(biomes); }
    Sequences sequences() noexcept override { return {&o_.at(DimensionId::overworld).sequences, &o_.sequence_settings_, o_.sequence_seed_}; }
    gameplay::FunctionSchedule* function_schedule() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &o_.schedule_ : nullptr;
    }
    bool* difficulty_lock() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &o_.difficulty_locked_ : nullptr;
    }
    std::vector<contracts::RunCommand>* running_commands() noexcept override { return o_.interpreter_ ? &o_.running_ : nullptr; }
    std::vector<EffectCommand>* effect_commands() noexcept override { return o_.interpreter_ ? &o_.enchanting_ : nullptr; }
    gameplay::RandomSequence& random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) override {
        auto& streams = o_.at(sequence_dimension()).sequences;
        auto it = streams.find(id);
        if (it == streams.end())
            it = streams.emplace(id, gameplay::RandomSequence::create(o_.sequence_seed_, hash, o_.sequence_settings_)).first;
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
               std::string flat_biome, gameplay::StorageWriter store_number, gameplay::StructurePrograms structures)
    : Oracle(bundle, seed, nullptr, std::move(data), level_random_seed, sequence_seed, floor_y, live_columns, layers, void_platform, tree, spawn, heading, std::move(spatial), habitat, std::move(flat_biome), store_number, std::move(structures)) {}

Oracle::Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, const WorldDump* state,
               std::shared_ptr<const gameplay::GameData> data, std::optional<std::int64_t> level_random_seed,
               std::optional<std::int64_t> sequence_seed, std::optional<std::int32_t> floor_y,
               bool live_columns, std::span<const FlatLayer> layers, bool void_platform,
               const std::optional<FlatTree>& tree, BlockPos spawn, float heading, Terrain::Handle spatial, bool habitat,
               std::string flat_biome, gameplay::StorageWriter store_number, gameplay::StructurePrograms structures)
    : terrain_base_(floor_y.value_or(bundle.world.min_y)), live_columns_(live_columns), void_platform_(void_platform),
      spatial_(std::move(spatial)), structure_programs_(std::move(structures)), overworld_spawn_(spawn), overworld_spawn_angle_(heading),
      native_plains_habitat_(habitat), flat_biome_(std::move(flat_biome)), biome_seed_(runtime::hashed_world_seed(seed)),
      bundle_(bundle), seed_(seed),
      sequence_seed_(sequence_seed.value_or(static_cast<std::int64_t>(seed))), data_(std::move(data)),
      ctx_(std::make_unique<Context>(*this)) {
    store_number_ = store_number;
    if (!bundle.rules) throw std::invalid_argument("oracle: bundle has no executable rules");
    if (habitat && (bundle.rules->id != contracts::portal_rules || tree || void_platform ||
                    (spatial_ ? !spatial_->has_population() : !floor_y && layers.empty())))
        throw std::invalid_argument("oracle: natural spawning requires v15 plains or biome population tables");
    if (!std::isfinite(heading)) throw std::invalid_argument("oracle: invalid overworld heading");
    if (!contracts::within_border(spawn)) throw std::invalid_argument("oracle: invalid overworld spawn");
    if (spatial_ && (!spatial_->matches(bundle, seed) || floor_y || !layers.empty() || tree || void_platform))
        throw std::invalid_argument("oracle: mismatched spatial generator");
    for (const auto level : contracts::level_order) {
        const auto* field = spatial_ ? spatial_->select(level) : nullptr;
        if (field) field->check_loot(data_.get());
        if (field && field->structures() && field->structures().get() != structure_program(level))
            throw std::invalid_argument("oracle: missing or replaced structure stage");
        if (const auto* pass = structure_program(level); pass &&
            (bundle.rules->id != contracts::portal_rules || void_platform || tree ||
             (spatial_ ? !spatial_->select(level) : level != DimensionId::overworld || (!floor_y && layers.empty())) ||
             !pass->matches_terrain(spatial_ ? spatial_->select(level) : nullptr) ||
             !pass->matches(bundle, seed, level)))
            throw std::invalid_argument("oracle: mismatched structure pass");
    }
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
               std::string flat_biome, gameplay::StorageWriter store_number, gameplay::StructurePrograms structures)
    : Oracle(bundle, seed, &state, std::move(data), level_random_seed, sequence_seed, floor_y, live_columns, layers, void_platform, tree, spawn, heading, std::move(spatial), habitat, std::move(flat_biome), store_number, std::move(structures)) {}

void Oracle::restore(const WorldDump& state) {
    const auto bad = [](std::string_view what) { throw std::invalid_argument(std::format("oracle: invalid state: {}", what)); };
    for (const auto& level : state.levels)
        for (const auto& e : level.entities) {
            if (!gameplay::detail::active_in_level(e, bundle_.rules->id, level.dimension, native_plains_habitat_)) bad("invalid or inactive entity kind");
            if (e.has_breeding_activity() && state.started > state.time) bad("future breeding startup");
            if (e.item_owner() && e.last_tick > state.time) bad("future item recipient tick");
            if (e.item_thrower() && e.last_tick > state.time) bad("future item thrower tick");
            if (e.has_item_portal_state()) {
                if (bundle_.rules->id != contracts::portal_rules) bad("item portal state is not active");
                if (e.last_tick > state.time || !e.item().portal.accepts(level.dimension)) bad("invalid item portal state");
            }
        }
    if (!state.valid_saved_pearls(bundle_)) bad("invalid saved pearl");
    const bool extended_players = bundle_.rules->id == contracts::portal_rules;
    if (state.spawn_monsters && !extended_players) bad("monster spawning requires v15");
    if (state.traders != gameplay::TraderSchedule{} && (!state.traders.valid() || !extended_players))
        bad("invalid wandering trader schedule");
    if (!state.schedule.empty() && !extended_players) bad("scheduled functions require v15");
    if (!state.siege.valid() || (state.siege != gameplay::SiegeState{} && !state.spawn_monsters)) bad("invalid zombie siege");
    if (state.insomnia_delay && (!state.spawn_monsters || state.insomnia_delay > 2380)) bad("invalid insomnia countdown");
    if (state.patrol_delay && (!state.spawn_monsters || state.patrol_delay > 13199)) bad("invalid patrol countdown");
    if (!state.raids.empty() && (!extended_players || !state.raids.valid())) bad("invalid raid state");
    if (state.spawn_water_ambient && !extended_players) bad("water ambient spawning requires v15");
    if (state.default_game_mode && (!extended_players || *state.default_game_mode > 3)) bad("default game mode");
    if (state.end_fight && (!extended_players || !state.end_fight->valid())) bad("End fight");
    if (!gameplay::valid_avatars(state, contracts::has_player_rules(bundle_.rules->id), extended_players, extended_players,
                                 extended_players)) bad("player avatar");
    if (bundle_.protocol != 772)
        for (const auto& row : state.players)
            if (row.avatar && row.avatar->locator.read().active()) bad("unsupported locator");
    if (!gameplay::detail::boats::valid_links(state)) bad("boat passengers");
    if (contracts::persistent_rules(bundle_.rules->id)) identities_.emplace(state);
    else if (state.has_entity_identity()) bad("persistent entity identities require newer rules");
    time_ = state.time;
    next_entity_id_ = state.next_entity_id;
    started_ = state.started;
    game_rules_ = gameplay::limited_game_rules(bundle_, state.game_rules);
    for (const auto& [name, value] : game_rules_)
        if (!check_game_rule(bundle_, {name, value}, data_ && data_->minecart_improvements)) bad("game rule");
    if (!state.command_storage.empty()) {
        if (bundle_.rules->id != contracts::portal_rules) bad("inactive command storage");
        if (!command_store_.restore(state.command_storage.image())) bad("command storage");
    }
    if (!state.templates.empty() && bundle_.rules->id != contracts::portal_rules) bad("inactive structure templates");
    templates_ = state.templates;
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
    if (state.day_time < 0) bad("day time");
    day_time_ = state.day_time;
    if (state.difficulty > contracts::max_difficulty) bad("difficulty");
    difficulty_ = state.difficulty;
    if (state.difficulty_locked && !extended_players) bad("difficulty lock");
    difficulty_locked_ = state.difficulty_locked;
    if (state.command_blocks && !extended_players) bad("command block setting");
    command_blocks_ = state.command_blocks;
    if (state.forced_modes && !state.command_blocks) bad("forced command modes");
    forced_modes_ = state.forced_modes;
    if (!state.host_rules.valid() || (state.host_rules != contracts::HostRules{} && !extended_players)) bad("server rules");
    host_rules_ = gameplay::limited_updates(state.host_rules);
    if (state.world_spawn && (!extended_players || !state.world_spawn->valid())) bad("overworld spawn");
    world_spawn_ = state.world_spawn;
    if (state.border != contracts::WorldBorder{} && (!extended_players || !state.border.valid())) bad("world border");
    border_ = state.border;
    default_game_mode_ = state.default_game_mode;
    spawn_monsters_ = state.spawn_monsters;
    traders_ = state.traders;
    schedule_ = state.schedule;
    insomnia_delay_ = state.insomnia_delay;
    siege_ = state.siege;
    patrol_delay_ = state.patrol_delay;
    raids_ = state.raids;
    spawn_water_ambient_ = state.spawn_water_ambient;
    end_fight_ = state.end_fight;
    if (!valid_weather(state.weather)) bad("weather");
    weather_ = state.weather;
    sequence_settings_ = state.sequence_settings;
    if (state.darkness && (!extended_players || *state.darkness > 11)) bad("darkness");
    sky_darken_ = state.darkness.value_or(usual_darkness());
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
        auto structure_bytes = gameplay::PendingStructureColumn::max_total;
        if (l.pending_structures.size() > gameplay::PendingStructureColumn::max_columns) bad("pending structures");
        for (const auto& [origin, value] : l.pending_structures) {
            if (!extended_players || !value.accepts(bundle_.protocol, l.dimension, origin) ||
                value.bytes().size() > structure_bytes) bad("invalid pending structures");
            structure_bytes -= value.bytes().size();
        }
        lv.pending_structures = l.pending_structures;
        lv.pending_bytes = gameplay::PendingStructureColumn::max_total - structure_bytes;
        for (const auto& [id, sequence] : l.sequences)
            if (id.empty() || !lv.sequences.emplace(id, sequence).second) bad("random sequence");
        for (const auto& p : l.presences) {
            const bool elsewhere = std::ranges::any_of(levels_, [&](const Level& other) { return other.presences.contains(p.player); });
            if (p.arrival && !extended_players) bad("section order requires v15");
            if (elsewhere || !lv.presences.emplace(p.player, p).second) bad("a player in two levels");
        }
        for (const auto& c : l.chunks) {
            // Check the column before converting its origin to block coordinates.
            constexpr auto bound = contracts::world_border / 16;
            if (c.pos.x < -bound || c.pos.x >= bound || c.pos.z < -bound || c.pos.z >= bound) bad("column outside world border");
            if ((c.level == ChunkLevel::unloaded && c.resumes != 0) || (c.level != ChunkLevel::unloaded && c.saved_at != 0))
                bad("chunk reload ticks");
            if (c.level != status_of(c.load)) bad("chunk status and load level disagree");
            if (lv.pending_structures.contains(c.pos) || (c.structures &&
                (!extended_players || !c.structures.accepts(bundle_.protocol, l.dimension, c.pos))))
                bad("invalid or inactive structures");
            if (!c.biomes.accepts(l.dimension)) bad("biomes for another dimension");
            if (c.inhabited_time < 0 || (c.inhabited_time && !extended_players)) bad("invalid or inactive inhabited time");
            ChunkInfo info{contracts::Generation{c.generation}, c.level, {c.load, c.simulation}, c.saved_at, c.resumes,
                           c.biomes, c.inhabited_time, c.structures};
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
        if (!l.valid_bound_inventories(false, false)) bad("invalid bound block inventory");
        if (!l.valid_spawners(false, false)) bad("invalid configured spawner");
        for (const auto& [pos, be] : l.block_entities) {
            column(pos);
            if (be.loot && (bundle_.rules->id != contracts::portal_rules ||
                (!be.components.empty() && be.components.protocol() != bundle_.protocol)))
                bad("inactive loot chest or incompatible components");
            if (be.loot && !gameplay::can_open_loot(data_.get(), be.loot))
                bad("sealed inventory requires its loot table");
            if (be.bound_inventory() && (bundle_.rules->id != contracts::portal_rules || !be.bound_protocol(bundle_.protocol)))
                bad("inactive or incompatible bound inventory");
            if (be.spawner && (bundle_.rules->id != contracts::portal_rules || !be.bound_protocol(bundle_.protocol))) bad("inactive spawner");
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
            if (e.position.y < lowest || e.position.y >= highest + e.rocket_ascent()) bad("entity height");
            if (!valid_velocity(e.velocity) && !shoved_cart(e, bundle_)) bad("entity velocity");
            if (e.piston_tick > state.time || !contracts::finite(e.piston_push) || std::abs(e.piston_push.x) > 0.51
                || std::abs(e.piston_push.y) > 0.51 || std::abs(e.piston_push.z) > 0.51)
                bad("entity piston push");
            if (!std::isfinite(e.fall_distance) || e.fall_distance < 0.0 || e.fall_distance > highest - lowest) bad("entity fall distance");
            if (const auto fault = entity_payload_fault(e)) bad(*fault);
            const auto owner = lv.chunks.find(contracts::chunk_of(contracts::block_of(e.position)));
            if (animal_species(e.kind) && (owner == lv.chunks.end() || !circuit::gameplay::valid_animal_height(e, bundle_, shape) || e.last_tick > time_))
                bad("stationary animal host or tick");
            if (!e.supports_leash(bundle_, shape)) bad("unsupported leash");
            if (!e.supports_locator(bundle_)) bad("unsupported locator");
            if (!e.supports_animal_variant(bundle_) || !e.supports_animal_attacker(bundle_) ||
                !e.supports_animal_effect_profile(bundle_) || !e.supports_animal_traits(bundle_) ||
                !e.supports_animal_name(bundle_) ||
                !e.supports_egg(bundle_) ||
                (e.kind == EntityKind::egg && (!e.seeded || e.last_tick > time_)))
                bad("invalid player egg");
            if (!e.supports_breeze(bundle_) || !e.supports_equipped(bundle_) ||
                !e.supports_hut_resident(bundle_) ||
                !e.supports_fire_mob(bundle_) || !e.supports_enderman(bundle_) || !e.supports_endermite(bundle_) ||
                (e.kind == EntityKind::endermite && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_)))
                bad("invalid endermite");
            if (!e.supports_trident(bundle_) ||
                (e.kind == EntityKind::trident && (!e.seeded || e.last_tick > time_)))
                bad("invalid trident");
            if (!e.supports_cart(bundle_)) bad("invalid minecart");
            if ((e.kind == gameplay::EntityKind::minecart || e.kind == gameplay::EntityKind::boat) &&
                e.vehicle_load() && e.vehicle_load()->loot &&
                !gameplay::can_open_vehicle(data_.get(), e.vehicle_load()->loot))
                bad("sealed vehicle requires its loot table");
            if (!e.supports_ominous_item(bundle_) || !e.supports_hanging(bundle_) || !e.supports_exhibit(bundle_) || !e.supports_eye(bundle_) ||
                ((e.kind == EntityKind::ominous_item_spawner || e.kind == EntityKind::eye_of_ender || e.exhibition() || e.hanging() || e.kind == EntityKind::evoker_fangs) && (!e.seeded || e.last_tick > time_)))
                bad("invalid ominous item");
            if (!e.supports_fireball(bundle_) ||
                (e.directional_projectile() && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_)))
                bad("invalid fireball");
            if (!e.supports_rocket(bundle_) ||
                (e.kind == EntityKind::firework_rocket && (!e.seeded || e.last_tick > time_)))
                bad("invalid firework rocket");
            if (e.uses_mob_payload() && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_))
                bad("invalid ground mob");
            if (e.spider_family() && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_))
                bad("invalid spider");
            if (e.kind == EntityKind::creeper && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_))
                bad("invalid creeper");
            if (!e.supports_fish(bundle_) ||
                (e.fish_family() && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_)))
                bad("invalid fish");
            if (!e.supports_zombie(bundle_) || !e.supports_skeleton(bundle_) ||
                (e.undead_family() && (owner == lv.chunks.end() || !e.seeded || e.last_tick > time_)))
                bad("invalid zombie");
            if (!e.supports_pearl(bundle_) ||
                (e.kind == EntityKind::ender_pearl && (!e.seeded || e.last_tick > time_)))
                bad("invalid player ender pearl");
            if (!e.supports_crossbow(bundle_, next_entity_id_)) bad("invalid crossbow shot");
            if (!e.supports_snowball(bundle_)) bad("invalid snowball");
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
                if (!adjacent || e.tick_count || e.returns || e.has_item_portal_state() || e.item_owner() || e.item_thrower())
                    bad("entity in an unknown column");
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
        return items::valid(s.item) && s.count >= 1 && s.count <= items::most_held(s) && items::valid_damage(s);
    };
    std::set<contracts::EntityId> customers;
    for (const auto& p : state.players) {
        if (!p.valid_merchant(bundle_) || (p.merchant.read().open() &&
            !customers.insert(p.merchant.read().target).second)) bad("invalid merchant session");
        if (!p.statistics.empty() && (bundle_.rules->id != contracts::portal_rules || p.player == contracts::PlayerKey{} ||
                                      !p.statistics.valid(bundle_.protocol)))
            throw std::invalid_argument("incompatible player statistics");
        if (!p.profile.empty() && (bundle_.rules->id != contracts::portal_rules || !p.valid_profile()))
            throw std::invalid_argument("incompatible player profile");
        if (!p.knowledge.empty() && (bundle_.rules->id != contracts::portal_rules || p.player == contracts::PlayerKey{}))
            throw std::invalid_argument("incompatible player knowledge");
        if (!p.valid_extra_equipment(bundle_) || !valid_stack(p.cursor) || !std::ranges::all_of(p.slots, valid_stack) || !std::ranges::all_of(p.table, valid_stack)
            || p.table_recipe < -1 || !std::ranges::all_of(p.cutter, valid_stack) || p.cutter_recipe < -1
            || !std::ranges::all_of(p.smith, valid_stack) || !std::ranges::all_of(p.grind, valid_stack)
            || !std::ranges::all_of(p.loom, valid_stack) || p.loom_pattern < -1 || p.xp_level < 0 || p.xp_total < 0
            || !std::isfinite(p.xp_progress) || p.xp_progress < 0.0f || p.xp_progress > 1.0f || !std::ranges::all_of(p.anvil, valid_stack)
            || p.anvil_name.size() > 4 * contracts::max_item_name || p.anvil_cost < 0 || !std::ranges::all_of(p.enchant, valid_stack)
            || !std::ranges::all_of(p.ender, valid_stack) || !std::ranges::all_of(p.cartography, valid_stack)
            || !std::ranges::all_of(p.beacon, valid_stack)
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
            || !contracts::valid_dimension(static_cast<std::uint8_t>(m.dimension)) || !m.valid_markers() || m.colors.size() != map_pixels)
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

bool Oracle::Context::spawn_light_ready(ChunkPos pos) const {
    const auto& source = o_.light_[static_cast<std::size_t>(dimension())];
    const auto previous = [&](ChunkPos p) { return source && source->loaded.contains(p); };
    const auto loaded = [&](ChunkPos p) { return o_.at(dimension()).level(p) != ChunkLevel::unloaded; };
    return loaded(pos) && gameplay::spawning::has_spawn_light(pos, previous, loaded);
}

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
    ctx_->replaced().reset();
    if (identities_) identities_->begin(dump());
    if (live_columns_) {
        for (auto& lv : levels_) {
            lv.access = {};
            for (const auto& [id, e] : lv.entities) lv.access.entity(e, time_);
            std::map<std::uint64_t, BlockPos> hoppers;
            for (const auto& [pos, be] : lv.block_entities)
                if (block_ticking(lv.simulation(contracts::chunk_of(pos)))) hoppers.emplace(be.order, pos);
            for (const auto& [index, pos] : hoppers) lv.access.hopper(pos, lv.block_entities.at(pos), time_);
        }
    }
    ++time_;
    section_changes_ = 0;
    appearances_.clear();
    protections_.clear();
    cart_paths_.clear();
    criteria_.clear();
    fitted_.clear();
    granted_.clear();
    trace_.clear();
    score_updates_.clear();
    block_effects_ = {};
    score_releases_.clear();
    boss_updates_.clear();
    storage_updates_.clear();
    placement_budget_ = {};
    function_budget_ = {};
    placement_updates_.clear();
    gameplay::score_events::begin(*ctx_);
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
        if (vanish) release_identity(e.uuid);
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
    auto& [weather_rng, poses, ignitions, hands, root, returning, strays, cut_lines] = *batch_;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto& c = commands[i];
        ctx_->use_level(c.dimension);
        ctx_->begin_root(Phase::commands, root++);
        contracts::Result<void> ticket_result;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(c.dimension)))
            ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
        else if (identities_ && !identities_->admit(c.body)) ticket_result = std::unexpected(contracts::ErrorCode::occupied);
        else if (const auto* add = contracts::get_if<contracts::AddTicket>(&c.body)) ticket_result = tickets_.add(*add, c.dimension, time_, bundle_.limits);
        else if (const auto* rem = contracts::get_if<contracts::RemoveTicket>(&c.body)) ticket_result = tickets_.remove(rem->ticket);
        else if (const auto* attack = contracts::get_if<contracts::PlayerAttack>(&c.body)) {
            const auto dead = gameplay::apply_attack(*ctx_, *attack, c.admission, ignitions, hands);
            if (!dead) ticket_result = std::unexpected(dead.error());
            else for (const auto& key : *dead) at(c.dimension).presences.erase(key);
        } else if (const auto* boat = contracts::get_if<contracts::PlayerBoat>(&c.body);
                   boat && boat->action == contracts::PlayerBoat::Action::strike) {
            ticket_result = gameplay::apply_boat_attack(*ctx_, *boat, c.admission, hands, poses);
        } else if (const auto* cart = contracts::get_if<contracts::PlayerCart>(&c.body); cart && cart->attack) {
            ticket_result = gameplay::apply_cart_attack(*ctx_, *cart, c.admission, hands, poses);
        } else if (const auto* strike = contracts::get_if<contracts::PlayerAttackAnimal>(&c.body)) {
            const auto dead = gameplay::apply_attack_animal(*ctx_, *strike, c.admission, ignitions, hands, poses);
            if (!dead) ticket_result = std::unexpected(dead.error());
            else for (const auto& key : *dead) at(c.dimension).presences.erase(key);
        } else if (const auto* move = contracts::get_if<contracts::PlayerTransport>(&c.body)) {
            if (!ctx_->transport_player(*move, c.dimension)) ticket_result = std::unexpected(contracts::ErrorCode::not_usable);
        } else if (gameplay::avatar_input(c.body)) {
            if (auto stray = gameplay::detail::boats::left_behind(*ctx_, c.body, returning)) strays.push_back(std::move(*stray));
            const auto check = gameplay::detail::check_pearl_return(*ctx_, c.body, next_entity_id_);
            auto parked = gameplay::detail::boats::parking(*ctx_, c.body);
            if (const auto from = check ? gameplay::departure(*ctx_, c.body) : std::nullopt) {
                ctx_->use_level(*from);
                gameplay::depart(*ctx_, contracts::get<contracts::PlayerPresence>(c.body).player);
                ctx_->use_level(c.dimension);
            }
            const auto presence = check ? gameplay::apply_avatar(*ctx_, c.body, poses, hands) :
                                          contracts::Result<contracts::PlayerPresence>(std::unexpected(check.error()));
            if (!presence) ticket_result = std::unexpected(presence.error());
            else {
                if (contracts::holds_alternative<contracts::PlayerPresence>(c.body) && !presence->present) {
                    returning.erase(presence->player);
                    if (!parked.empty()) gameplay::detail::boats::park(*ctx_, presence->player, std::move(parked),
                        [&](EntityId id) {
                            gameplay::detail::boats::removed(*ctx_, id);
                            at(ctx_->dimension()).entities.erase(id);
                        });
                    suspend_pearls(presence->player);
                    for (const auto& l : levels_)
                        for (const auto& [id, e] : l.entities)
                            if (e.kind == EntityKind::fishing_bobber && e.fishing().owner == presence->player)
                                cut_lines.insert(e.uuid);
                } else if (presence->present) {
                    const auto it = players_.find(presence->player);
                    if (it != players_.end() && (!it->second.pearls.empty() || !it->second.saved_boat.empty()))
                        returning.try_emplace(it->first, it->second.avatar.value().dimension);
                }
                auto destination = c.dimension;
                if (contracts::holds_alternative<contracts::PlayerRespawn>(c.body)) {
                    ignitions.erase(presence->player);
                    destination = ctx_->peek_player(presence->player)->avatar->dimension;
                }
                for (auto& l : levels_)
                    if (!presence->present || &l != &at(destination)) l.presences.erase(presence->player);
                if (presence->present) {
                    auto& online = at(destination).presences;
                    const auto [entry, added] = online.try_emplace(presence->player);
                    const Presence next{presence->player, presence->position, presence->spectator, presence->held};
                    if (bundle_.rules->id == contracts::portal_rules)
                        gameplay::detail::update_presence(online, at(destination).section_occupants(), entry->second, next, added);
                    else entry->second = next;
                }
            }
        } else if (contracts::holds_alternative<contracts::LevelsStarted>(c.body)) {
            started_ = time_ - 1;
            if (!interpreter_.on_load.empty())
                (void)schedule_.add({static_cast<std::int64_t>(time_) - 1, true, "minecraft:load"}, true);
            restart_weather(weather_);
            for (auto& level : levels_)
                for (auto& entry : level.entities) {
                    restart_arrow_clock(entry.second, ctx_->data());
                    if (entry.second.kind == EntityKind::fishing_bobber) cut_lines.insert(entry.second.uuid);
                }
        } else if (const auto* place = contracts::get_if<contracts::StoredPlacement>(&c.body)) {
            auto outcome = apply_stored_placement(*ctx_, c.admission, *place, scoreboard_, command_store_, placement_budget_, store_number_);
            placement_updates_.push_back({c.admission, *place, std::move(outcome)});
            continue;
        } else if (const auto* write = contracts::get_if<contracts::CommandStorage>(&c.body)) {
            const auto outcome = command_store_.apply(*write);
            storage_updates_.push_back({c.admission, *write, outcome});
            if (!outcome) ticket_result = std::unexpected(outcome.error() == StorageError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* bar = contracts::get_if<contracts::BossMutation>(&c.body)) {
            const auto outcome = bossbars_.apply(*bar);
            boss_updates_.push_back({c.admission, *bar, outcome});
            if (!outcome) ticket_result = std::unexpected(outcome.error() == BossError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* score = contracts::get_if<contracts::ScoreMutation>(&c.body)) {
            const auto outcome = scoreboard_.apply(*score);
            runtime::ScoreUpdate update{c.admission, *score, outcome};
            if (outcome) update.profiles = gameplay::score_events::labels(*ctx_, scoreboard_, *score);
            if (const auto* op = std::get_if<contracts::ScoreMutation::Operate>(&score->write)) {
                const auto& from = op->source;
                if (const auto v = scoreboard_.get({from.holder(), from.objective()})) update.source = *v;
            }
            score_updates_.push_back(std::move(update));
            if (!outcome) ticket_result = std::unexpected(outcome.error() == ScoreError::capacity
                ? contracts::ErrorCode::capacity_exceeded : contracts::ErrorCode::invalid_argument);
        } else if (const auto* rule = contracts::get_if<contracts::SetGameRule>(&c.body)) {
            ticket_result = check_game_rule(bundle_, *rule, data_ && data_->minecart_improvements);
            if (ticket_result) set_game_rule(bundle_, game_rules_, *rule);
        } else if (const auto* day = contracts::get_if<contracts::SetDayTime>(&c.body)) {
            if (day->time < 0) ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
            else day_time_ = day->time;
        } else if (const auto* choice = contracts::get_if<contracts::SetDefaultGameMode>(&c.body)) {
            default_game_mode_ = choice->mode;
        } else if (const auto* home = contracts::get_if<contracts::SetWorldSpawn>(&c.body)) {
            world_spawn_ = *home;
        } else if (const auto* change = contracts::get_if<contracts::WorldBorderChange>(&c.body)) {
            change->apply(border_);
        } else if (const auto* setting = contracts::get_if<contracts::SetCommandBlocks>(&c.body)) {
            command_blocks_ = setting->enabled;
            forced_modes_ = setting->force_modes;
        } else if (const auto* host = contracts::get_if<contracts::SetHostRules>(&c.body)) {
            host_rules_ = gameplay::limited_updates(host->rules);
            if (host->rules.hardcore) difficulty_ = contracts::max_difficulty;
        } else if (const auto* set = contracts::get_if<contracts::SetDifficulty>(&c.body)) {
            if (set->difficulty > contracts::max_difficulty) ticket_result = std::unexpected(contracts::ErrorCode::invalid_argument);
            else if (!host_rules_.hardcore) difficulty_ = set->difficulty;
        } else if (const auto* weather = contracts::get_if<contracts::SetWeather>(&c.body)) {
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

void Oracle::release_identity(entity::Uuid uuid) {
    if (identities_) identities_->remove(uuid);
    if (scoreboard_.forget_entity(uuid)) {
        const auto preceding = score_updates_.size() + boss_updates_.size() +
                               storage_updates_.size() + placement_updates_.size();
        score_releases_.emplace_back(preceding, uuid);
    }
}

runtime::CommandPrefix Oracle::apply_command_prefix(const std::vector<contracts::Command>& commands) {
    if (commands.empty()) throw std::invalid_argument("oracle: empty command prefix");
    const auto first = batch_ ? batch_->roots : 0;
    const auto score_offset = batch_ ? score_updates_.size() : 0;
    const auto release_offset = batch_ ? score_releases_.size() : 0;
    const auto boss_offset = batch_ ? boss_updates_.size() : 0;
    const auto storage_offset = batch_ ? storage_updates_.size() : 0;
    const auto placement_offset = batch_ ? placement_updates_.size() : 0;
    const auto offset = batch_ ? trace_.size() : 0;
    execute(commands);
    auto result = runtime::capture_command_prefix(time_, first, std::span(trace_).subspan(offset), players_,
                                                  appearances_, commands, protections_,
                                                  [&](DimensionId d, BlockPos p) -> const BlockEntity* {
                                                      const auto& blocks = at(d).block_entities;
                                                      const auto it = blocks.find(p);
                                                      return it == blocks.end() ? nullptr : &it->second;
                                                  },
                                                  [&](DimensionId d, EntityId id) -> const Entity* {
                                                      const auto& actors = at(d).entities;
                                                      const auto it = actors.find(id);
                                                      return it == actors.end() ? nullptr : &it->second;
                                                  });
    result.scores.assign(score_updates_.begin() + score_offset, score_updates_.end());
    result.score_releases.assign(score_releases_.begin() + release_offset, score_releases_.end());
    result.bossbars.assign(boss_updates_.begin() + boss_offset, boss_updates_.end());
    result.command_storage.assign(storage_updates_.begin() + storage_offset, storage_updates_.end());
    result.placements.assign(placement_updates_.begin() + placement_offset, placement_updates_.end());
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
    // Functions due now run before any level, as the overworld's first
    // block-tick roots. Later block ticks continue their numbering. They see
    // the new game time but the day time before its step.
    std::uint64_t functions = 0;
    if (!enchanting_.empty()) {
        ctx_->use_level(DimensionId::overworld);
        ctx_->begin_root(Phase::block_ticks, functions++);
        ctx_->command_program().run_effects(enchanting_);
    }
    for (const auto& command : std::exchange(running_, {})) {
        ctx_->use_level(DimensionId::overworld);
        ctx_->begin_root(Phase::block_ticks, functions++);
        ctx_->command_program().run_command(command);
    }
    // Functions that find no work left in this tick wait for the next one.
    if (!function_budget_.empty()) {
        for (const auto& entry : runtime::detail::BlockProgramState::early_functions(schedule_, interpreter_, static_cast<std::int64_t>(time_))) {
            if (function_budget_.empty()) break;
            ctx_->use_level(DimensionId::overworld);
            ctx_->begin_root(Phase::block_ticks, functions++);
            ctx_->command_program().run_function(shared_spawn(), entry, true);
        }
    }
    while (!function_budget_.empty()) {
        const auto entry = schedule_.take_due(static_cast<std::int64_t>(time_));
        if (!entry) break;
        ctx_->use_level(DimensionId::overworld);
        ctx_->begin_root(Phase::block_ticks, functions++);
        ctx_->command_program().run_function(shared_spawn(), *entry);
    }
    if (game_rule_value(bundle_, game_rules_, "doDaylightCycle") != 0) {
        if (day_time_ == INT64_MAX) throw std::overflow_error("oracle: day time exhausted");
        ++day_time_;
    }
    std::map<DimensionId, std::vector<Entity>> resumed;
    const auto bring_back = [&](DimensionId host, std::vector<Entity> group) {
        const auto column = contracts::chunk_of(contracts::block_of(group.front().position));
        if (!gameplay::detail::boats::hold_root(tickets_, column, host, time_, bundle_.limits))
            throw std::overflow_error("oracle: no ticket for returning boat");
        for (auto& body : gameplay::detail::boats::resume_root(std::move(group), next_entity_id_, bundle_))
            resumed[host].push_back(std::move(body));
    };
    for (auto& stray : batch_->strays) bring_back(stray.host, std::move(stray.group));
    for (const auto& [key, host] : batch_->pearl_returns) {
        auto& account = players_.at(key);
        if (!account.saved_boat.empty()) bring_back(host, std::exchange(account.saved_boat, {}));
        auto& saved = account.pearls;
        for (const auto& p : saved) {
            if (next_entity_id_ == UINT64_MAX || !gameplay::detail::hold_returning_pearl(tickets_, p, time_, bundle_.limits))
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
            run_tick_list(level, TickList::block, level == DimensionId::overworld ? functions : 0);
            run_tick_list(level, TickList::fluid);
        }
        ctx_->begin_root(Phase::chunks, 0);
        tickets_.expire(time_, level);
        if (level == DimensionId::the_end) gameplay::detail::arena::refresh(*ctx_, tickets_);
        apply_levels(level, true);
        if (auto queue = resumed.find(level); queue != resumed.end()) {
            auto& lv = at(level);
            lv.last_active = time_;
            for (auto& e : queue->second) {
                gameplay::detail::boats::seat_returned(*ctx_, e);
                if (!e.is_vehicle() && e.kind != EntityKind::ender_pearl)
                    gameplay::detail::order_mob(lv.presences, lv.section_occupants(), e, e.position, true);
                if (!lv.entities.emplace(e.id, e).second) throw std::logic_error("oracle: duplicate pearl");
                appearances_.emplace(std::pair{level, e.id}, e);
                gameplay::detail::record_arrival(*ctx_, e);
            }
        }
        std::vector<Presence> landing;
        if (level == DimensionId::the_nether && !nether_arrivals_.empty()) accept_nether_arrivals(landing);
        if (level == DimensionId::the_end && !end_arrivals_.empty()) accept_end_arrivals(landing);
        bool on_foot = false;
        for (auto& trip : forward) {
            if (trip.destination != level) continue;
            if (!on_foot) ctx_->begin_root(Phase::chunks, 2);
            on_foot = true;
            if (trip.gate && !trip.gate->search.nearest()) find_portal(level, trip.gate->search);
            at(level).last_active = time_;
            landing.push_back(gameplay::detail::land_player(*ctx_, trip, shared_yaw()));
        }
        const auto retire_lines = [&] {
            if (bundle_.rules->id != contracts::portal_rules) return;
            const auto& lv = at(level);
            std::vector<EntityId> stale;
            for (const auto& [id, e] : lv.entities) {
                if (e.kind != EntityKind::fishing_bobber) continue;
                const auto p = contracts::chunk_of(contracts::block_of(e.position));
                const auto owner = e.fishing().owner;
                const auto* inventory = ctx_->peek_player(owner);
                if (batch_->cut_lines.contains(e.uuid) || lv.level(p) == ChunkLevel::unloaded ||
                    ((!entity_ticking(lv.simulation(p)) || !lv.resumed(p, time_)) &&
                     (!lv.presences.contains(owner) || !inventory || !gameplay::detail::line_held(*inventory, e.position))))
                    stale.push_back(id);
            }
            if (stale.empty()) return;
            ctx_->begin_root(Phase::chunks, 6);
            for (auto id : stale) gameplay::detail::discard_line(*ctx_, id, lv.entities.at(id).position);
        };
        if (!loaded(level)) {
            retire_lines();
            continue;
        }
        // Idle: no players and no forced chunks for too long.
        const bool active = !at(level).presences.empty() || tickets_.keeps_active(level);
        if (active) at(level).last_active = time_;
        if (level == DimensionId::the_end && end_fight_ && gameplay::detail::arena::running(tickets_, time_)) {
            ctx_->begin_root(Phase::chunks, 7);
            gameplay::detail::arena::advance(*ctx_);
        }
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
            gameplay::animal::natural_groups(*ctx_, shared_spawn(), std::move(habitat));
        }
        if (level == DimensionId::overworld && (native_plains_habitat_ || spawn_monsters_) &&
            bundle_.rules->id == contracts::portal_rules && !at(level).presences.empty() &&
            game_rule_value(bundle_,game_rules_,"doMobSpawning") && game_rule_value(bundle_,game_rules_,"doTraderSpawning") &&
            gameplay::spawning::trader_due(traders_)) {
            std::vector<ChunkPos> ticking;
            const auto& lv = at(level);
            for (const auto& [pos, info] : lv.chunks)
                if (info.level != ChunkLevel::unloaded && entity_ticking(info.levels.simulation) &&
                    lv.resumed(pos,time_) && gameplay::player_near(lv.presences,pos)) ticking.push_back(pos);
            ctx_->begin_root(Phase::chunks,8);
            gameplay::spawning::trade_caravan(*ctx_,traders_,ticking,seed_);
        }
        const auto* monster_terrain = spawn_monsters_ && level != DimensionId::overworld && spatial_
            ? spatial_->select(level) : nullptr;
        const bool monster_level = level == DimensionId::overworld || (monster_terrain && monster_terrain->has_population());
        if (spawn_monsters_ && level == DimensionId::overworld)
            gameplay::spawning::decide_siege(*ctx_, siege_, seed_);
        if (spawn_monsters_ && monster_level && difficulty_ &&
            !at(level).presences.empty() && game_rule_value(bundle_, game_rules_, "doMobSpawning")) {
            std::vector<ChunkPos> ticking;
            const auto& lv = at(level);
            const auto& light = light_[static_cast<std::size_t>(level)];
            const auto previous_light = [&](ChunkPos c) { return light && light->loaded.contains(c); };
            const auto present = [&](ChunkPos c) { return lv.level(c) != ChunkLevel::unloaded; };
            for (const auto& [pos, info] : lv.chunks)
                if (info.level != ChunkLevel::unloaded && entity_ticking(info.levels.simulation) &&
                    lv.resumed(pos, time_) && gameplay::player_near(lv.presences, pos) &&
                    gameplay::spawning::has_spawn_light(pos, previous_light, present))
                    ticking.push_back(pos);
            ctx_->begin_root(Phase::chunks, 4);
            const auto sea = spatial_ ? spatial_->sea_level() : bundle_.world.min_y + 1;
            gameplay::spawning::spawn_monsters(*ctx_, shared_spawn(), sea, weather_, std::move(ticking), seed_, &patrol_delay_, &insomnia_delay_, &siege_);
        }
        if (spawn_water_ambient_ && level == DimensionId::overworld &&
            !at(level).presences.empty() && game_rule_value(bundle_, game_rules_, "doMobSpawning")) {
            std::vector<ChunkPos> ticking;
            const auto& lv = at(level);
            for (const auto& [pos, info] : lv.chunks)
                if (info.level != ChunkLevel::unloaded && entity_ticking(info.levels.simulation) &&
                    lv.resumed(pos, time_) && gameplay::player_near(lv.presences, pos))
                    ticking.push_back(pos);
            ctx_->begin_root(Phase::chunks, 5);
            const auto sea = spatial_ ? spatial_->sea_level() : bundle_.world.min_y + 1;
            gameplay::spawning::spawn_fish(*ctx_, shared_spawn(), sea, std::move(ticking));
        }
        if (bundle_.rules->id == contracts::portal_rules &&
            (!at(level).presences.empty() || !raids_.empty()) && awake) {
            ctx_->begin_root(Phase::chunks, 6);
            gameplay::detail::raids::tick(*ctx_, &at(level).presences);
        }
        retire_lines();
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
                        *ctx_, key, avatar, batch_->poses.get(key).pose,
                        gameplay::detail::spawn_in_border(*ctx_, shared_spawn()));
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
                        const auto p = gameplay::detail::land_player(*ctx_, *trip, shared_yaw());
                        if (trip->destination == level) landing.push_back(p);
                        else if (!gameplay::detail::add_presence(at(trip->destination).presences, at(trip->destination).section_occupants(), p))
                            throw std::logic_error("oracle: duplicate returning player");
                        ctx_->use_level(level);
                    } else forward.push_back(*trip);
                }
            }
        }
        for (const auto& p : landing)
            if (!gameplay::detail::add_presence(at(level).presences, at(level).section_occupants(), p))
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
    gameplay::score_events::finish(*ctx_);
    batch_.reset();
    failed_ = false;
}

void Oracle::set_column_levels(DimensionId level, ChunkPos c, ChunkLevels levels, bool temporary,
                               gameplay::StructureBirth* prepared) {
    auto& lv = at(level);
    const auto current = lv.level(c);
    const auto want = status_of(levels.load);
    if (const auto known = lv.chunks.find(c); known != lv.chunks.end()) known->second.levels = levels;
    if (current == want) return;
    ctx_->use_level(level);
    const auto origin = contracts::chunk_origin(c);
    if (current == ChunkLevel::unloaded) {
        const auto stage = lv.pending_structures.find(c);
        if (stage != lv.pending_structures.end() && !structure_program(level))
            throw std::runtime_error("unfinished structure column requires its generation stage");
        contracts::Generation generation{};
        Tick resumes{};
        std::optional<gameplay::GeneratedColumn> created;
        std::optional<gameplay::StructureBirth> structures;
        auto pending_size = lv.pending_bytes;
        if (const auto* pass = structure_program(level); pass && !lv.chunks.contains(c)) {
            const auto existing = [&](ChunkPos p) -> std::optional<gameplay::ColumnStructures> {
                if (auto it = lv.chunks.find(p); it != lv.chunks.end()) return it->second.structures;
                if (auto it = lv.pending_structures.find(p); it != lv.pending_structures.end())
                    return it->second.structures();
                return {};
            };
            if (temporary && !prepared) throw std::logic_error("oracle: missing temporary structure plan");
            const auto partial = [&](ChunkPos p) -> const gameplay::PendingStructureColumn* {
                if (auto it = lv.pending_structures.find(p); it != lv.pending_structures.end()) return &it->second;
                return nullptr;
            };
            const auto room = [&](const gameplay::StructureBirth& birth) -> std::optional<std::size_t> {
                for (const auto& [pos, entry] : birth.origins)
                    if (lv.chunks.contains(pos)) return {};
                return birth.pending_size(c, lv.pending_structures, lv.pending_bytes);
            };
            if (prepared) {
                std::size_t metadata = 64u << 20;
                if (!prepared->prepare(bundle_, level, c, existing, partial, metadata))
                    throw std::logic_error("oracle: invalid structure pass");
                structures.emplace(std::move(*prepared));
            } else {
                structures.emplace(pass->settle(bundle_, level, c,
                    stage == lv.pending_structures.end() ? nullptr : &stage->second, existing, partial,
                    [&](const auto& birth) { return room(birth).has_value(); }));
            }
            gameplay::check_structure_loot(data_.get(), *structures);
            const auto size = room(*structures);
            if (!size) throw std::runtime_error("structure origin budget or ownership");
            pending_size = *size;
        }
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
        } else if (const auto* profile = spatial_ ? spatial_->select(level) : nullptr) {
            created.emplace(*profile, c, *ctx_);
            auto& objects = created->objects;
            const auto& cells = created->cells;
            if (objects.size() > UINT64_MAX - lv.next_block_entity_order)
                throw std::overflow_error("oracle: exhausted generated block entity order");
            for (auto& [p, box] : objects) {
                box.order = lv.next_block_entity_order++;
                if (!lv.block_entities.emplace(p, std::move(box)).second)
                    throw std::logic_error("oracle: generated block entity collision");
            }
            const auto states = profile->palette();
            for (const auto& update : created->fluids) {
                const auto type = update.state.type();
                const Tick delay = update.delay ? *update.delay : type == BlockType::water ? 5 : level == DimensionId::the_nether &&
                                   bundle_.rules->id == contracts::portal_rules ? 10 : 30;
                if (time_ > UINT64_MAX - delay || lv.next_suborder == UINT64_MAX)
                    throw std::overflow_error("oracle: exhausted terrain schedule");
                const auto target = update.block ? (type == BlockType::other ? registry_tick_target(update.state) : 0) :
                    identities_ && bundle_.rules->id == contracts::portal_rules ? fluid_ticks::target(update.state) : 0;
                const auto index = static_cast<int>(update.block ? TickList::block : TickList::fluid);
                lv.ticks[index].emplace_back(update.pos, type, time_ + delay, 0, lv.next_suborder++, target);
                if (!lv.tick_index[index][{update.pos, type}].insert(target).second)
                    throw std::logic_error("oracle: duplicate generated turn");
            }
            for (std::size_t i = 0; i < cells.size(); ++i) {
                if (!cells[i]) continue;
                const auto state = states[cells[i]];
                const int dy = static_cast<int>(i / 256);
                lv.blocks[{origin.x + static_cast<int>(i % 16), bundle_.shape(level).min_y + dy,
                           origin.z + static_cast<int>(i / 16 % 16)}] = state;
                if (ticks_section_randomly(state)) ++lv.random_ticking[{c, dy / 16}];
            }
        } else if (level == DimensionId::overworld) {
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
        if (structures) {
            lv.pending_structures.erase(c);
            lv.pending_structures.merge(structures->origins);
            for (auto& [pos, change] : structures->adjustments) {
                if (auto it = lv.pending_structures.find(pos); it != lv.pending_structures.end())
                    it->second = std::move(change.pending);
                else lv.chunks.at(pos).structures = std::move(change.after);
            }
            lv.pending_bytes = pending_size;
            arriving.structures = std::move(structures->index);
            if (!structures->objects.empty()) {
                if (created || structures->objects.size() > UINT64_MAX - lv.next_block_entity_order)
                    throw std::logic_error("oracle: incompatible structure objects or exhausted order");
                for (const auto& [p, device] : structures->objects) {
                    auto object = device.initial();
                    object.order = lv.next_block_entity_order++;
                    if (!lv.block_entities.emplace(p,std::move(object)).second)
                        throw std::logic_error("oracle: duplicate structure device");
                }
            }
            for (const auto& [p, state] : structures->writes) {
                const std::pair key{c, (p.y - bundle_.shape(level).min_y) >> 4};
                if (const auto at = lv.blocks.find(p); at != lv.blocks.end() &&
                    ticks_section_randomly(at->second) && --lv.random_ticking[key] == 0)
                    lv.random_ticking.erase(key);
                if (state.is_air()) lv.blocks.erase(p);
                else lv.blocks[p] = state;
                if (ticks_section_randomly(state)) ++lv.random_ticking[key];
            }
        }
        arriving = {generation, want, levels, 0, resumes, arriving.biomes, arriving.inhabited_time, arriving.structures};
        ++lv.light_version;
        ctx_->record(TraceKind::chunk_loaded, origin, generation.value, static_cast<std::uint64_t>(want), 0);
        if (created) Terrain::install_entities(*ctx_, created->residents);
        if (structures) structures->install_residents(*ctx_);
        if (created && native_plains_habitat_) gameplay::animal::first_animals(*ctx_, c, seed_);
    } else if (want == ChunkLevel::unloaded) {
        gameplay::detail::boats::gather(*ctx_, c);
        ctx_->record(TraceKind::chunk_unloaded, origin, lv.chunks[c].generation.value, 0, 0);
        for (auto& [id, e] : lv.entities) {
            const auto cell = contracts::block_of(e.position);
            if (contracts::chunk_of(cell) != c) continue;
            // A pending return belongs to this load. The entity is still
            // saved, so cancel its return without removing it a second time.
            if (e.returns != 0) e.returns = 0;
            else ctx_->record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(gameplay::RemovalReason::unloaded), 0);
        }
        for (auto& [p, e] : lv.block_entities)
            if (contracts::chunk_of(p) == c) gameplay::save_moving_block(e, bundle_);
        lv.chunks[c].level = ChunkLevel::unloaded;
        lv.chunks[c].saved_at = (temporary || live_columns_) ? time_ : time_ + 1;
        lv.chunks[c].resumes = 0;
        ++lv.light_version;
    } else {
        ctx_->record(TraceKind::chunk_level_changed, origin, static_cast<std::uint64_t>(current),
                     static_cast<std::uint64_t>(want), 0);
        lv.chunks[c].level = want;
    }
}

void Oracle::apply_levels(DimensionId level, bool regular) {
    if (regular) at(level).raised.clear();
    const auto desired = tickets_.levels(level);
    std::set<contracts::ChunkKey> keys;
    for (const auto& [c, info] : at(level).chunks)
        if (info.level != ChunkLevel::unloaded) keys.insert({level, c});
    for (const auto& [c, l] : desired) keys.insert(c);
    for (const auto& key : keys) {
        auto& lv = at(key.dimension);
        const auto c = key.pos;
        const auto it = desired.find(key);
        auto levels = it == desired.end() ? ChunkLevels{} : it->second;
        if (it == desired.end() && lv.access.holds(c)) levels = {33, 33};
        // Entities that stood in a column with ticking blocks only start a tick later.
        if (regular && live_columns_ && block_ticking(lv.simulation(c)) && !entity_ticking(lv.simulation(c)) &&
            entity_ticking(levels.simulation))
            lv.raised.insert(c);
        set_column_levels(key.dimension, c, levels, false);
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
    if (bundle_.rules->id == contracts::portal_rules) back = saved_order(lv, back);
    const auto first = next_entity_id_;
    for (const auto& [chunk, old] : back) {
        ctx_->use_level(level);
        const auto vehicle = ctx_->vehicle_of(old);
        auto node = lv.entities.extract(old);
        auto& e = node.mapped();
        if (next_entity_id_ == UINT64_MAX) throw std::overflow_error("oracle: entity ids exhausted");
        e.id = EntityId{next_entity_id_++};
        e.returns = 0;
        e.place = {};
        if (vehicle.value) {
            auto& hull = lv.entities.at(vehicle);
            gameplay::detail::travel::rename_rider(hull, old, e.id);
            if (vehicle.value >= first) gameplay::detail::travel::rename_rider(appearances_.at({level, vehicle}), old, e.id);
        }
        gameplay::restart_entity_clock(e, bundle_);
        if (e.undead_family()) e.undead().activity.idle_ticks = 0;
        else if (e.kind == gameplay::EntityKind::endermite) e.endermite().activity.idle_ticks = 0;
        else if (e.kind == gameplay::EntityKind::creeper) {
            // Only a true unload gives this identity a fresh running ID.
            // Hot checkpoint recovery retains the in-progress countdown.
            auto& creeper = e.creeper();
            creeper.swell = 0;
            creeper.swell_dir = -1;
            creeper.activity.idle_ticks = 0;
        } else if (e.fish_family()) {
            e.fish().activity = {};
            e.fish().idle_ticks = 0;
        }
        e.contact = {};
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
    for (auto n = first; n < next_entity_id_; ++n) {
        auto& e = lv.entities.at(EntityId{n});
        if (!e.undead_family() || !e.undead().can_pick_up_loot) continue;
        gameplay::detail::order_mob(lv.presences, lv.section_occupants(), e, e.position, true);
        appearances_.at({level, e.id}).undead().set_arrival(e.undead().arrival());
    }
}

// The entities of a column in the order in which it was saved: by section,
// where those below zero follow the others, and by the time each came into
// its section. What rides is saved within its vehicle.
std::vector<std::pair<ChunkPos, EntityId>> Oracle::saved_order(const Level& lv, const std::vector<std::pair<ChunkPos, EntityId>>& back) {
    const auto before = [&](EntityId a, EntityId b) {
        const auto& x = lv.entities.at(a);
        const auto& y = lv.entities.at(b);
        const auto height = [](const Entity& e) { return static_cast<int>(std::floor(e.position.y / 16)); };
        const int p = height(x), q = height(y);
        if (p != q) return (p < 0) != (q < 0) ? p >= 0 : p < q;
        // The last id that existed when it came, itself included.
        const auto came = [](const Entity& e) { return e.place.moved() ? e.place.last : e.id.value; };
        if (came(x) != came(y)) return came(x) < came(y);
        if (x.place.tick != y.place.tick) return x.place.tick < y.place.tick;
        return x.place.turn < y.place.turn;
    };
    std::map<ChunkPos, std::vector<EntityId>> columns;
    std::set<EntityId> seated;
    for (const auto& [chunk, id] : back) {
        columns[chunk].push_back(id);
        for (const auto rider : gameplay::detail::travel::riders(lv.entities.at(id))) seated.insert(rider);
    }
    std::vector<std::pair<ChunkPos, EntityId>> out;
    for (auto& [chunk, ids] : columns) {
        std::ranges::stable_sort(ids, before);
        std::vector<EntityId> open;
        for (const auto root : ids) {
            if (seated.contains(root)) continue;
            open.assign(1, root);
            while (!open.empty()) {
                const auto id = open.back();
                open.pop_back();
                out.emplace_back(chunk, id);
                auto riders = gameplay::detail::travel::riders(lv.entities.at(id));
                open.insert(open.end(), riders.rbegin(), riders.rend());
            }
        }
    }
    if (out.size() != back.size()) throw std::logic_error("oracle: riders without their vehicle");
    return out;
}

void Oracle::run_tick_list(DimensionId level, TickList list, std::uint64_t root) {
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
    // fluid tick, or one of a block without rules of its own or of an
    // observer, does not (lava_flow, leaves_decay, wire_watchers). A tick
    // scheduled for the same block while the drained one waits is pending on
    // its own and stays so.
    for (const auto& t : due) {
        auto entry = lv.tick_index[l].find({t.pos, t.block});
        if (entry == lv.tick_index[l].end() || !entry->second.erase(t.registry_target))
            throw std::logic_error("oracle: missing scheduled target");
        if (entry->second.empty()) lv.tick_index[l].erase(entry);
        if (list == TickList::block && gameplay::drained_tick_counts(bundle_.rules->id, t.block)) lv.drained.insert({t.pos, t.block});
    }
    for (std::size_t i = 0; i < due.size(); ++i) {
        if (list == TickList::block) lv.drained.erase({due[i].pos, due[i].block});
        ctx_->begin_root(phase, root + i);
        run_scheduled_tick(*ctx_, list, due[i]);
    }
}

std::string_view Oracle::biome_at(DimensionId level, BlockPos pos) const {
    const auto& shape = bundle_.shape(level);
    if (!in_world(shape, pos)) return {};
    const auto cell = biome_zoom::sample(biome_seed_, pos);
    const BlockPos first{4 * cell.x, 4 * cell.y, 4 * cell.z};
    const auto at = contracts::chunk_of(first);
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->request({level, at}, r->reads);
#endif
    const int h = std::clamp(first.y - shape.min_y, 0, shape.height - 1);
    const int x = (first.x - 16 * at.x) / 4, z = (first.z - 16 * at.z) / 4;
    const auto idx = static_cast<std::size_t>((h / 4 * 4 + z) * 4 + x);
    const auto& map = levels_[static_cast<std::size_t>(level)].chunks;
    const auto found = map.find(at);
    if (found != map.end() && found->second.biomes) {
        const auto& saved = found->second.biomes;
        const auto slot = saved.cells().empty() ? 0 : saved.cells()[idx];
        return saved.palette()[slot];
    }
    if (const auto* profile = spatial_ ? spatial_->select(level) : nullptr; profile && profile->biomes()) {
        if (!contracts::within_border(first)) return {};
        const auto& field = *profile->biomes();
        return field.palette()[field.cell(at, idx)];
    }
    if (level == DimensionId::the_nether) return "minecraft:nether_wastes";
    if (level == DimensionId::the_end) return "minecraft:the_end";
    return flat_biome_;
}

void Oracle::run_random_ticks(DimensionId level) {
    if (game_rule_value(bundle_, game_rules_, "randomTickSpeed") <= 0 && !gameplay::thunderstorm(*ctx_)) return;
    const auto& shape = bundle_.shape(level);
    auto& lv = at(level);
    std::vector<ChunkPos> ticking;
    for (const auto& [chunk, info] : lv.chunks)
        if (info.level != ChunkLevel::unloaded && random_ticks_run(bundle_.rules->random_ticks, info.levels.simulation, chunk, lv.presences))
            ticking.push_back(chunk);
    std::uint64_t index = 0;
    for (const auto chunk : gameplay::random_tick_order(std::move(ticking), bundle_.rules->id == contracts::portal_rules)) {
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
        if (e.returns == 0 && entity_ticking(lv.simulation(chunk)) && lv.resumed(chunk, time_) &&
            !lv.raised.contains(chunk)) ids.push_back(id);
    }
    gameplay::detail::effect_commands::each_tick(*ctx_, ids);
    if (!enchanting_.empty()) {
        ctx_->begin_root(Phase::entities, UINT64_MAX);
        ctx_->command_program().run_effects(enchanting_);
    }
    std::uint64_t slot{};
    bool return_ready = false;
    if (bundle_.rules->id == contracts::portal_rules) {
        for (const auto id : ids)
            if (!ctx_->vehicle_of(id).value) run_with_riders(level, ids, id, return_ready);
        return;
    }
    for (const auto id : ids) {
        const gameplay::detail::EntityTurn turn{slot++, started_};
        ctx_->begin_root(Phase::entities, id.value);
        const auto it = lv.entities.find(id);
        const bool leaves = it != lv.entities.end() && (gameplay::detail::transferring_item(*ctx_, it->second) ||
                                                        gameplay::detail::travel::departs(*ctx_, id, false));
        if (!leaves) {
            gameplay::detail::run_entity_turn(*ctx_, id, turn);
            if (!enchanting_.empty()) ctx_->command_program().run_effects(enchanting_);
            if (!gameplay::detail::travel::departs(*ctx_, id, true)) continue;
        }
        change_level(level, id, return_ready);
    }
}

// A body, then everything that sits on it once its own turn is over, each
// followed by its own riders. A rider that already had its turn because it
// sat down only now has another one.
void Oracle::run_with_riders(DimensionId level, const std::vector<EntityId>& ids, EntityId id, bool& spawn_held) {
    namespace travel = gameplay::detail::travel;
    const auto slot = std::ranges::find(ids, id) - ids.begin();
    auto& entities = at(level).entities;
    ctx_->begin_root(Phase::entities, id.value);
    if (const auto it = entities.find(id); it != entities.end() &&
        (gameplay::detail::transferring_item(*ctx_, it->second) || travel::departs(*ctx_, id, false)))
        return change_level(level, id, spawn_held);
    gameplay::detail::run_entity_turn(*ctx_, id, {static_cast<std::uint64_t>(slot), started_});
    if (!enchanting_.empty()) ctx_->command_program().run_effects(enchanting_);
    if (travel::departs(*ctx_, id, true)) return change_level(level, id, spawn_held);
    const auto body = entities.find(id);
    if (body == entities.end()) return;
    for (const auto rider : travel::riders(body->second)) {
        if (std::ranges::find(ids, rider) == ids.end() || ctx_->vehicle_of(rider) != id) continue;
        auto& seated = entities.at(rider);
        if (seated.last_tick == time_) seated.last_tick = time_ - 1;
        run_with_riders(level, ids, rider, spawn_held);
    }
}

// New ids for a party that leaves its level: a vehicle gets its own after
// all that sits on it.
void Oracle::renew_party(Party& party, std::size_t index) {
    for (const auto rider : gameplay::detail::travel::riders(party[index])) {
        const auto seat = static_cast<std::size_t>(std::ranges::find(party, rider, &Entity::id) - party.begin());
        renew_party(party, seat);
        gameplay::detail::travel::rename_rider(party[index], rider, party[seat].id);
    }
    if (next_entity_id_ == UINT64_MAX) throw std::overflow_error("oracle: entity ids exhausted");
    gameplay::detail::travel::renew(party[index], EntityId{next_entity_id_++}, bundle_);
}

Oracle::Party Oracle::take_party(DimensionId from, EntityId id, gameplay::RuleContext::Renamed* renamed) {
    namespace travel = gameplay::detail::travel;
    auto& source = at(from);
    const auto& lead = source.entities.at(id);
    std::vector<EntityId> members{id};
    if (lead.kind != EntityKind::item)
        for (std::size_t i = 0; i < members.size(); ++i)
            for (const auto rider : travel::riders(source.entities.at(members[i]))) members.push_back(rider);
    for (const auto member : members)
        for (const auto key : travel::seated_players(source.entities.at(member))) {
            travel::rise(*ctx_, key);
            source.presences.erase(key);
        }
    Party party;
    for (const auto member : members) {
        auto node = source.entities.extract(member);
        if (!node) throw std::logic_error("oracle: missing traveller");
        ctx_->record(TraceKind::entity_removed, contracts::block_of(node.mapped().position), member.value,
                     static_cast<std::uint64_t>(RemovalReason::changed_dimension), 0);
        party.push_back(std::move(node.mapped()));
    }
    if (bundle_.rules->id == contracts::portal_rules) renew_party(party, 0);
    if (renamed)
        for (std::size_t i = 0; i < party.size(); ++i) renamed->emplace_back(members[i], party[i].id);
    return party;
}

gameplay::RuleContext::Renamed Oracle::transfer(DimensionId from, EntityId id, DimensionId to, Vec3 place) {
    gameplay::detail::leads::depart(*ctx_, id);
    gameplay::RuleContext::Renamed renamed;
    auto party = take_party(from, id, &renamed);
    party.front().position = place;
    ctx_->use_level(to);
    at(to).last_active = time_;
    settle_party(to, party, 0);
    ctx_->use_level(from);
    return renamed;
}

void Oracle::change_level(DimensionId from, EntityId id, bool& spawn_held) {
    namespace travel = gameplay::detail::travel;
    auto& source = at(from);
    const auto& lead = source.entities.at(id);
    // An item remembers the kind of its portal. For the others the block
    // at the contact tells it.
    bool via_nether = false;
    if (lead.kind == EntityKind::item) via_nether = lead.item().portal.nether_entry.has_value();
    else via_nether = travel::route(*ctx_, lead) == travel::Route::nether;
    const bool outbound = from == DimensionId::overworld;
    if (outbound && !via_nether && end_arrivals_.empty())
        gameplay::detail::request_end_platform(tickets_, time_, bundle_.limits);
    if (lead.kind != EntityKind::item) gameplay::detail::leads::depart(*ctx_, id);
    auto party = take_party(from, id);
    if (outbound && !via_nether) {
        end_arrivals_.push_back(std::move(party));
        return;
    }
    std::optional<gameplay::detail::NetherTrip> trip;
    if (via_nether) {
        trip = gameplay::detail::plan_trip(*ctx_, party.front());
        const auto dest = outbound ? DimensionId::the_nether : DimensionId::overworld;
        find_portal(dest, trip->search);
        gameplay::detail::request_gate_column(tickets_, time_, bundle_.limits, dest, trip->search);
        if (outbound) {
            nether_arrivals_.emplace_back(std::move(party), *trip);
            return;
        }
    }
    constexpr auto target = DimensionId::overworld;
    ctx_->use_level(target);
    if (trip || !spawn_held) {
        if (!trip) {
            gameplay::detail::request_return_column(tickets_, time_, bundle_.limits, gameplay::detail::arrival_site(gameplay::detail::spawn_in_border(*ctx_, shared_spawn())));
            spawn_held = true;
        }
        apply_levels(target);
        at(target).last_active = time_;
    }
    const auto turned = trip ? gameplay::detail::finish_trip(*ctx_, party.front(), *trip)
                             : gameplay::detail::return_arrival(*ctx_, party.front(), gameplay::detail::arrival_site(gameplay::detail::spawn_in_border(*ctx_, shared_spawn())), shared_yaw());
    settle_party(target, party, turned);
    ctx_->use_level(from);
}

void Oracle::settle_party(DimensionId level, Party& party, float turned, std::vector<Presence>* waiting) {
    auto& lv = at(level);
    std::map<EntityId, EntityId> carriers;
    std::vector<EntityId> members;
    for (const auto& member : party) {
        members.push_back(member.id);
        for (const auto rider : gameplay::detail::travel::riders(member)) carriers.emplace(rider, member.id);
    }
    for (auto& member : party) {
        const auto id = member.id;
        if (const auto carrier = carriers.find(id); carrier != carriers.end())
            gameplay::detail::travel::ride_along(lv.entities.at(carrier->second), member, turned);
        if (member.kind != EntityKind::item) {
            gameplay::detail::travel::enter_level(member, level);
            gameplay::detail::order_mob(lv.presences, lv.section_occupants(), member, member.position, true);
        }
        const auto [it, inserted] = lv.entities.emplace(id, std::move(member));
        if (!inserted) throw std::logic_error("oracle: duplicate traveller");
        appearances_.emplace(std::pair{level, id}, it->second);
        gameplay::detail::record_arrival(*ctx_, it->second);
    }
    for (const auto member : members) {
        const auto& hull = lv.entities.at(member);
        for (const auto key : gameplay::detail::travel::seated_players(hull)) {
            const auto p = gameplay::detail::travel::settle(*ctx_, hull, key, turned);
            if (waiting) waiting->push_back(p);
            else if (!gameplay::detail::add_presence(lv.presences, lv.section_occupants(), p))
                throw std::logic_error("oracle: duplicate seated player");
        }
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

void Oracle::accept_nether_arrivals(std::vector<Presence>& waiting) {
    constexpr auto target = DimensionId::the_nether;
    auto& world = at(target);
    world.last_active = time_;
    ctx_->begin_root(Phase::chunks, 1);
    for (auto& [party, trip] : nether_arrivals_) {
        if (!trip.search.nearest()) find_portal(target, trip.search);
        const auto turned = gameplay::detail::finish_trip(*ctx_, party.front(), trip);
        settle_party(target, party, turned, &waiting);
    }
    nether_arrivals_.clear();
}

void Oracle::accept_end_arrivals(std::vector<Presence>& waiting) {
    constexpr auto target = DimensionId::the_end;
    auto& world = at(target);
    world.last_active = time_;
    ctx_->begin_root(Phase::chunks, 1);
    gameplay::detail::place_end_platform(*ctx_);
    for (auto& party : end_arrivals_) {
        const auto turned = gameplay::detail::end_arrival(party.front());
        settle_party(target, party, turned, &waiting);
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
        if (!ctx_->border().contains(pos)) continue;
        ctx_->begin_root(Phase::block_entities, o);
        run_block_entity(*ctx_, pos);
    }
}

// As a tick computes it, from the day time before it advances. Commands of
// blocks and functions run after that and can change what it follows from.
std::uint8_t Oracle::usual_darkness() const {
    return sky_darken(weather_, day_time_ - (game_rule_value(bundle_, game_rules_, "doDaylightCycle") != 0 ? 1 : 0));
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
    d.templates = templates_;
    d.day_time = day_time_;
    if (sky_darken_ != usual_darkness()) d.darkness = sky_darken_;
    d.difficulty = difficulty_;
    d.difficulty_locked = difficulty_locked_;
    d.command_blocks = command_blocks_;
    d.forced_modes = forced_modes_;
    d.host_rules = host_rules_;
    d.world_spawn = world_spawn_;
    d.border = border_;
    d.default_game_mode = default_game_mode_;
    d.spawn_monsters = spawn_monsters_;
    d.traders = traders_;
    d.schedule = schedule_;
    d.insomnia_delay = insomnia_delay_;
    d.siege = siege_;
    d.patrol_delay = patrol_delay_;
    d.raids = raids_;
    d.spawn_water_ambient = spawn_water_ambient_;
    d.end_fight = end_fight_;
    d.weather = weather_;
    d.sequence_settings = sequence_settings_;
    for (const auto level : contracts::level_order) {
        const auto& lv = levels_[static_cast<std::size_t>(level)];
        if (lv.chunks.empty() && lv.presences.empty() && !lv.last_active && lv.sequences.empty() &&
            lv.pending_structures.empty()) continue;
        auto& l = d.level(level);
        l.pending_structures = lv.pending_structures;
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
                                info.biomes, info.inhabited_time, info.structures});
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
