// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/generation_meter.hpp>
#include <circuit/gameplay/packed_column.hpp>
#include <circuit/gameplay/prepared_column.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include "generated_column.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include "internal.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {

Terrain::Terrain() = default;
Terrain::Terrain(const Terrain&) = default;
Terrain::~Terrain() = default;
bool Terrain::has_initial_blocks() const noexcept { return !initial_blocks_.empty(); }

std::expected<Terrain::Handle, std::string> Terrain::create(
    const contracts::VersionBundle& bundle, std::uint64_t seed,
    std::span<const std::string> materials, Sample sample, BiomeField::Handle biomes,
    std::optional<std::int32_t> sea_level, Materials kind, WeatherTable weather, PopulationTable population,
    std::optional<contracts::ChunkPos> initial_spawn_chunk, StructureSurvey survey) {
    if (biomes && !biomes->matches(bundle, seed))
        return std::unexpected("biome source differs from the terrain seed or release");
    if (!sample || materials.empty() || materials.size() > 255 ||
        bundle.world.height <= 0 || bundle.world.height > 384 ||
        bundle.world.height % 16 || bundle.world.min_y % 16)
        return std::unexpected("invalid overworld terrain definition");
    if (sea_level && (*sea_level < bundle.world.min_y ||
                      *sea_level > static_cast<std::int64_t>(bundle.world.min_y) + bundle.world.height))
        return std::unexpected("sea level outside the generator settings range");
    std::shared_ptr<Terrain> result(new Terrain);
    result->version_ = bundle.id;
    result->seed_ = seed;
    result->shape_ = bundle.world;
    result->survey_ = std::move(survey);
    if (initial_spawn_chunk) {
        constexpr auto edge = contracts::world_border / 16;
        const auto [x, z] = *initial_spawn_chunk;
        if (!bundle.rules || bundle.rules->id != contracts::portal_rules || x < -edge || x >= edge ||
            z < -edge || z >= edge) return std::unexpected("invalid initial spawn search chunk");
        result->initial_spawn_chunk_ = initial_spawn_chunk;
    }
    result->sea_level_ = sea_level.value_or(bundle.world.min_y + 1);
    if (weather.size() > 256) return std::unexpected("too many climate profiles");
    for (const auto& [key, value] : weather) {
        if (key.empty() || !(value.temperature >= -2.f && value.temperature <= 2.f))
            return std::unexpected("invalid biome weather");
    }
    if (population.size() > 256) return std::unexpected("too many biome population profiles");
    result->has_spawn_costs_ = std::ranges::any_of(population, [](const auto& entry) {
        return !entry.second.costs.empty();
    });
    result->population_ = std::move(population);
    result->weather_ = std::move(weather);
    result->palette_.push_back(blocks::air());
    for (const auto& name : materials) {
        // Sediment and upright deepslate are installed by the surface
        // pass. Later neighbour changes still use ordinary block updates.
        BlockState state;
        if (name == "minecraft:cave_air") state = blocks::cave_air();
        else if (name == "minecraft:water") state = blocks::water_source();
        else if (name == "minecraft:lava") state = lava_source();
        else if (kind == Materials::natural && (name == "minecraft:gravel" || name == "minecraft:sand" ||
                                                name == "minecraft:deepslate" || name == "minecraft:basalt" ||
                                                name == "minecraft:warped_nylium" || name == "minecraft:crimson_nylium" ||
                                                name == "minecraft:soul_sand" || name == "minecraft:red_sand" ||
                                                name == "minecraft:ice" || name == "minecraft:powder_snow")) {
            const auto id = registry::find_block(bundle.schema.content_release, name);
            if (!id) return std::unexpected("unavailable natural surface block");
            state = BlockState::registered(registry::block(*id).default_state);
        } else {
            const std::array layer{FlatLayer{name, 1}};
            const auto expanded = expand_flat_layers(bundle, layer);
            if (!expanded || expanded->size() != 1)
                return std::unexpected("invalid terrain material");
            state = expanded->front();
        }
        if (state == blocks::air() || std::ranges::find(result->palette_, state) != result->palette_.end())
            return std::unexpected("invalid or repeated terrain material");
        result->palette_.push_back(state);
    }
    result->sample_ = std::move(sample);
    result->biomes_ = std::move(biomes);
    return result;
}

Terrain::Handle Terrain::with_structures(Handle finished, Structures program) {
    if (!finished || !program || finished->structures_ || finished->has_dimensions())
        throw std::invalid_argument("inconsistent structure stage");
    std::shared_ptr<Terrain> result(new Terrain(*finished));
    result->survey_ = {};
    result->structures_ = std::move(program);
    if (!result->structures_->matches_terrain(result.get()))
        throw std::invalid_argument("mismatched structure stage");
    return result;
}

Terrain::Handle Terrain::with_features(const contracts::VersionBundle& bundle, Handle ground,
                                        std::vector<BlockState> palette, Sample sample, InitialFluids fluids, InitialBlocks blocks,
                                        InitialEntities entities, std::vector<std::string> loot_tables) {
    if ((entities && (!bundle.rules || bundle.rules->id != contracts::portal_rules)) ||
        !ground || ground->structures_ || !sample || !ground->matches(bundle, ground->seed_) || ground->has_dimensions() ||
        ground->contacts_ || palette.size() > material_limit || palette.size() < ground->palette_.size() ||
        !std::equal(ground->palette_.begin(), ground->palette_.end(), palette.begin()))
        throw std::invalid_argument("inconsistent decoration source");
    for (std::size_t i = ground->palette_.size(); i < palette.size(); ++i) {
        auto state = physics::registry_state_of(palette[i]);
        if (!state || !registry::to_wire(bundle.schema.content_release, *state) ||
            (!blocks && !registry::block_entity_type(*state).empty()) ||
            std::find(palette.begin(), palette.begin() + i, palette[i]) != palette.begin() + i)
            throw std::invalid_argument("unavailable or repeated feature material");
    }
    std::shared_ptr<Terrain> result(new Terrain(*ground));
    result->cache_.reset();
    result->survey_ = {};
    result->unchanged_ = {};
    result->sample_ = std::move(sample);
    result->palette_ = std::move(palette);
    for (std::size_t i = ground->palette_.size(); i < result->palette_.size(); ++i) {
        const auto key = registry::block_of(*physics::registry_state_of(result->palette_[i]));
        if (key && registry::game_name(*key).ends_with("_leaves")) result->trees_ = true;
    }
    for (auto& table : loot_tables) result->loot_tables_.push_back(std::move(table));
    if (fluids) result->initial_fluids_.push_back(std::move(fluids));
    if (entities) result->initial_entities_.push_back(std::move(entities));
    if (blocks) {
        result->initial_blocks_.push_back(std::move(blocks));
        for (auto i = ground->palette_.size(); i < result->palette_.size(); ++i) {
            const auto raw = *physics::registry_state_of(result->palette_[i]);
            // End portal cells have no server-side mutable object. The
            // boundary codecs synthesize their empty record on demand.
            if (!registry::block_entity_type(raw).empty() &&
                registry::game_name(registry::block_of(raw).value()) != "end_portal")
                result->entity_slots_.set(i);
        }
    }
    return result;
}

void Terrain::check_loot(const GameData* data) const {
    for (const auto& table : loot_tables_) {
        if (table == DeferredLoot::bonus_name) {
            if (has_bonus_loot(data)) continue;
        } else if (data) {
            const auto found = data->reward_tables.find(table);
            if (found != data->reward_tables.end() && found->second) continue;
        }
        throw std::invalid_argument("missing generated loot table " + table);
    }
}

GeneratedColumn::GeneratedColumn(const Terrain& source, contracts::ChunkPos pos, RuleContext& ctx) {
    cells = source.column(pos, &fluids);
    objects = source.initial_blocks(pos, cells);
    settle(source, pos, ctx);
}

GeneratedColumn::GeneratedColumn(const Terrain& source, const PreparedColumn& prepared, contracts::ChunkPos pos, RuleContext& ctx)
    : cells(prepared.cells), fluids(prepared.fluids), objects(prepared.objects) {
    settle(source, pos, ctx);
}

void GeneratedColumn::settle(const Terrain& source, contracts::ChunkPos pos, RuleContext& ctx) {
    for (const auto& [site, box] : objects)
        if (box.loot && !can_open_loot(ctx.data(), box.loot))
            throw std::invalid_argument("sealed inventory requires its loot table");
    residents = source.initial_entities(pos, ctx.sky().day_time);
    for (const auto& actor : residents)
        if ((actor.kind == EntityKind::minecart || actor.kind == EntityKind::boat) && actor.vehicle_load() &&
            actor.vehicle_load()->loot && !can_open_vehicle(ctx.data(), actor.vehicle_load()->loot))
            throw std::invalid_argument("sealed vehicle requires its loot table");
}

void check_structure_loot(const GameData* data, const StructureBirth& birth) {
    for (const auto& [site, device] : birth.objects) {
        if (device.table.empty() || device.host == StructureDevice::Host::brushable) continue;
        if (!can_open_loot(data, {DeferredLoot::Table::named, device.seed, device.table}))
            throw std::invalid_argument("sealed inventory requires its loot table");
    }
    for (const auto& cart : birth.carts)
        if (!can_open_vehicle(data, {DeferredLoot::Table::named, cart.seed, "minecraft:chests/abandoned_mineshaft"}))
            throw std::invalid_argument("sealed vehicle requires its loot table");
}

std::vector<Entity> Terrain::initial_entities(contracts::ChunkPos pos, std::int64_t day_time) const {
    std::vector<Entity> residents;
    for (const auto& emit : initial_entities_) emit(pos, residents, day_time);
    for (const auto& e : residents) {
        // A resident of a template arrives complete, with its own random
        // state. The remaining kinds are finished by the level at admission.
        const bool complete = e.seeded && (e.has_active_kind(contracts::portal_rules) || e.has_breeding_activity());
        const bool chest_cart = e.kind == EntityKind::minecart && e.matches_kind() &&
            e.minecart().load.type() == CartType::chest && e.minecart().load->loot &&
            e.minecart().load->loot.id() == "minecraft:chests/abandoned_mineshaft";
        const bool elder = e.kind == EntityKind::elder_guardian && e.matches_kind() && e.mob().persistent;
        const bool city = e.kind == EntityKind::shulker ||
            (e.kind == EntityKind::item_frame && e.matches_kind() && e.wall().object.valid(false) &&
             e.wall().object.item == contracts::ItemStack{items::elytra,1} &&
             e.position == e.wall().object.center(false));
        const bool mansion = (e.kind == EntityKind::vindicator || e.kind == EntityKind::evoker ||
                               e.kind == EntityKind::allay) && e.matches_kind() && e.mob().persistent;
        const bool admitted = complete || mansion || city || elder || chest_cart ||
            e.kind == EntityKind::end_crystal || e.kind == EntityKind::witch || e.kind == EntityKind::cat ||
            (e.kind == EntityKind::drowned && e.matches_kind() && e.zombie().persistent);
        if (!admitted || !e.matches_kind() || e.id.value || e.uuid != entity::Uuid{} || e.last_tick || e.returns || e.tick_count ||
            !contracts::within_border(e.position) || !shape_.contains_position_y(e.position.y) ||
            contracts::chunk_of(contracts::block_of(e.position)) != pos ||
            entity_payload_fault(e))
            throw std::invalid_argument("invalid feature entity or owner column");
    }
    return residents;
}

void StructureBirth::install_residents(RuleContext& ctx) const {
    if (carts.empty() && elders.empty()) return;
    if (elders.size() > 4096 || carts.size() > 4096-elders.size() ||
        !ctx.can_spawn_linked(static_cast<unsigned>(carts.size()+elders.size())))
        throw std::overflow_error("insufficient identities for structure residents");
    for (const auto& [cell, seed] : carts) {
        CartData data{.type = CartType::chest};
        data.slots.resize(CartData::capacity(data.type));
        data.loot = {DeferredLoot::Table::named, seed, "minecraft:chests/abandoned_mineshaft"};
        Entity actor{EntityKind::minecart};
        actor.position = {cell.x + .5, cell.y + .5, cell.z + .5};
        actor.minecart().load = CartRecord(std::move(data));
        detail::record_spawn(ctx, ctx.spawn_entity(actor), actor);
    }
    for (auto site : elders) {
        Entity actor{EntityKind::elder_guardian};
        actor.position = {site.x + .5, static_cast<double>(site.y), site.z + .5};
        actor.mob().persistent = true;
        detail::record_spawn(ctx, ctx.spawn_entity(actor), actor);
    }
}

void Terrain::install_entities(RuleContext& ctx, std::span<const Entity> residents) {
    if (residents.empty()) return;
    if (residents.size() > UINT32_MAX || !ctx.can_spawn_linked(static_cast<unsigned>(residents.size())))
        throw std::overflow_error("insufficient identities for feature entities");
    for (const auto& e : residents)
        detail::record_spawn(ctx, ctx.spawn_entity(e), e);
}

Terrain::BlockEntities Terrain::initial_blocks(contracts::ChunkPos pos, const Cells& cells) const {
    BlockEntities result;
    if (!has_initial_blocks()) return result;
    if (cells.size() != static_cast<std::size_t>(shape_.height) * 256)
        throw std::invalid_argument("wrong column size for initial objects");
    for (const auto& emit : initial_blocks_) emit(pos, result);
    std::size_t expected = 0;
    const auto origin = contracts::chunk_origin(pos, shape_.min_y);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto slot = cells[i];
        if (slot >= palette_.size()) throw std::invalid_argument("unknown initial material");
        if (!entity_slots_[slot]) continue;
        ++expected;
        const auto p = contracts::BlockPos{origin.x + static_cast<int>(i & 15),
                                           origin.y + static_cast<int>(i >> 8),
                                           origin.z + static_cast<int>((i >> 4) & 15)};
        const auto found = result.find(p);
        if (found == result.end()) throw std::invalid_argument("missing generated block entity");
        const auto& box = found->second;
        if (!palette_[slot].is(box.kind) || box.order || !box.valid_spawner() || !box.valid_loot() ||
            !box.valid_heart() || (box.heart && !heart_block(palette_[slot])) ||
            !box.valid_treasure() || (box.treasure && !brushable(palette_[slot])) ||
            !box.valid_hive() || (box.hive && !hive_block(palette_[slot])) ||
            !box.valid_pot() || !box.valid_sign() || !box.valid_sensor() || !box.valid_shrieker() ||
            !box.valid_program() || !box.valid_trial() || !box.valid_conduit() || !box.valid_gateway() || !box.valid_catalyst() || !box.valid_jukebox() || !box.valid_campfire() ||
            vibration::sensor(palette_[slot]) != bool(box.sensor) ||
            vibration::shrieker(palette_[slot]) != bool(box.shrieker) ||
            bool(command_cell::mode(palette_[slot])) != bool(box.program) ||
            !trial_cell::matches(palette_[slot], box.trial) ||
            conduit::block(palette_[slot]) != bool(box.conduit) ||
            gateway::block(palette_[slot]) != bool(box.gateway) ||
            catalyst::block(palette_[slot]) != bool(box.catalyst))
            throw std::invalid_argument("invalid generated block entity");
    }
    if (expected != result.size()) throw std::invalid_argument("orphan generated block entity");
    return result;
}

std::expected<Terrain::Handle, std::string> Terrain::with_dimension(
    const contracts::VersionBundle& bundle, Handle primary, contracts::DimensionId level, Handle terrain) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || !primary || !terrain ||
        !primary->matches(bundle, primary->seed_) || !primary->biomes_ || !terrain->biomes_ ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)) ||
        primary->select(level) || terrain->has_dimensions())
        return std::unexpected("inconsistent terrain dimensions");
    const auto& shape = bundle.shape(level);
    if (terrain->seed_ != primary->seed_ || terrain->version_ != bundle.id ||
        terrain->shape_.min_y != shape.min_y || terrain->shape_.height != shape.height)
        return std::unexpected("terrain dimension differs from the world seed, release or build height");
    const auto index = static_cast<std::size_t>(level) - 1;
    std::shared_ptr<Terrain> result(new Terrain(*primary));
    std::shared_ptr<BiomeField> field(new BiomeField(*primary->biomes_));
    field->others_[index] = terrain->biomes_;
    if (terrain->biomes_->climate_ties() == ClimateTies::column) field->ties_ = ClimateTies::column;
    result->biomes_ = std::move(field);
    result->others_[index] = std::move(terrain);
    return result;
}

bool Terrain::matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept {
    if (seed != seed_ || version_ != bundle.id ||
        shape_.min_y != bundle.world.min_y || shape_.height != bundle.world.height) return false;
    if (!has_dimensions() && initial_entities_.empty()) return true;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
    if (!has_dimensions()) return true;
    for (const auto level : contracts::level_order) {
        const auto* profile = select(level);
        if (!profile) continue;
        const auto& extent = bundle.shape(level);
        if (profile->shape_.height != extent.height || profile->shape_.min_y != extent.min_y) return false;
    }
    return true;
}

// Only immutable generation results enter this cache. Persistence still
// compares every saved cell and verifies the original field on recovery.
class Terrain::ColumnCache {
    using Key = contracts::ChunkPos;
    static constexpr std::size_t column_limit = 4096;
    struct Entry {
        Key pos;
        std::shared_ptr<const PackedColumn> column;
        [[nodiscard]] std::size_t cost() const noexcept { return sizeof(Entry) + column->bytes(); }
    };
    using Saved = std::shared_ptr<const Entry>;
    std::mutex lock_;
    std::list<Saved> recent_;
    std::map<Key, std::list<Saved>::iterator> index_;
    std::size_t budget_;
    std::size_t used_{};

public:
    explicit ColumnCache(std::size_t bytes) : budget_(bytes) {}
    [[nodiscard]] std::size_t budget() const noexcept { return budget_; }

    // Do not hold the lock while sampling, expanding or copying a
    // column. A background checkpoint may read the same field.
    [[nodiscard]] Saved get(Key pos) {
        const std::lock_guard guard(lock_);
        const auto it = index_.find(pos);
        if (it == index_.end()) return {};
        recent_.splice(recent_.begin(), recent_, it->second);
        return *it->second;
    }

    void remember(Key pos, const Cells& cells, const FluidUpdates& pending) {
        if (pending.size() > budget_ / sizeof(FluidUpdate)) return;
        remember(pos, std::make_shared<const PackedColumn>(cells, pending));
    }

    void remember(Key pos, std::shared_ptr<const PackedColumn> column) {
        auto entry = std::make_shared<const Entry>(pos, std::move(column));
        const auto cost = entry->cost();
        if (cost > budget_) return;
        const std::lock_guard guard(lock_);
        if (index_.contains(pos)) return;
        while (used_ > budget_ - cost || recent_.size() >= column_limit) {
            const auto& last = *recent_.back();
            used_ -= last.cost();
            index_.erase(last.pos);
            recent_.pop_back();
        }
        recent_.push_front(std::move(entry));
        try {
            index_.emplace(pos, recent_.begin());
        } catch (...) {
            recent_.pop_front();
            throw;
        }
        used_ += cost;
    }
};

Terrain::Handle Terrain::cache_columns(Handle source, std::size_t bytes) {
    if (!source) return source;
    std::size_t count = 1;
    for (const auto& other : source->others_) count += bool(other);
    const auto share = bytes / count;
    if (count == 1 && (source->cache_ ? source->cache_->budget() : 0) == share) return source;
    std::shared_ptr<Terrain> result(new Terrain(*source));
    result->cache_ = share ? std::make_shared<ColumnCache>(share) : nullptr;
    for (auto& other : result->others_) if (other) other = cache_columns(std::move(other), share);
    return result;
}

Terrain::Handle Terrain::with_unchanged(Handle pass, Unchanged below) {
    std::shared_ptr<Terrain> result(new Terrain(*pass));
    result->unchanged_ = std::move(below);
    return result;
}

Terrain::Handle Terrain::with_pool(Handle source, Pool pool) {
    std::shared_ptr<Terrain> result(new Terrain(*source));
    result->pool_ = std::move(pool);
    return result;
}

namespace {
// Every processor has a vector maximum of signed numbers.
Terrain::MaterialId highest(const Terrain::Cells& cells) {
    std::int16_t result = std::numeric_limits<std::int16_t>::min();
    for (const auto id : cells) result = std::max(result, static_cast<std::int16_t>(id ^ 0x8000));
    return static_cast<Terrain::MaterialId>(result ^ 0x8000);
}
} // namespace

std::shared_ptr<const PreparedColumn> Terrain::prepare(contracts::ChunkPos pos) const {
    auto result = std::make_shared<PreparedColumn>();
    result->cells = column(pos, &result->fluids);
    result->objects = initial_blocks(pos, result->cells);
    return result;
}

std::shared_ptr<const PackedColumn> Terrain::packed(contracts::ChunkPos pos) const {
    const auto known = [&]() -> std::shared_ptr<const PackedColumn> {
        const auto entry = cache_ ? cache_->get(pos) : nullptr;
        return entry ? entry->column : nullptr;
    };
    if (auto entry = known()) return entry;
    if (auto same = unchanged_ ? unchanged_(pos) : nullptr) {
        if (cache_) cache_->remember(pos, same);
        return same;
    }
    FluidUpdates updates;
    const auto cells = column(pos, &updates);
    if (auto entry = known()) return entry;
    return std::make_shared<const PackedColumn>(cells, updates);
}

Terrain::Cells Terrain::column(contracts::ChunkPos pos, FluidUpdates* pending) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("terrain outside the overworld border");
    if (pending) pending->clear();
    if (cache_) {
        if (const auto entry = cache_->get(pos)) {
            const GenerationMeter::Scope scope("column from a cache", cache_.get(), pos);
            if (pending) *pending = entry->column->updates();
            return entry->column->unpack();
        }
    }
    if (const auto same = unchanged_ ? unchanged_(pos) : nullptr) {
        if (cache_) cache_->remember(pos, same);
        if (pending) *pending = same->updates();
        return same->unpack();
    }
    // A save may ask first, before gameplay installs this column. Keep
    // its original queue for the later installation in either order.
    FluidUpdates scratch;
    auto* updates = cache_ && !pending ? &scratch : pending;
    auto cells = contacts_ ? contacts_(pos, updates) : sample_(pos);
    if (cells.size() != static_cast<std::size_t>(shape_.height) * 256 ||
        highest(cells) >= palette_.size())
        throw std::invalid_argument("invalid terrain column");
    if (updates && !initial_fluids_.empty()) {
        FluidUpdates extra;
        for (const auto& emit : initial_fluids_) emit(pos, extra);
        if (!extra.empty()) {
            // Later features and cooling can replace a proposed spring.
            // A queued aquifer update already owns the site's first turn.
            // Turns of blocks have a list of their own.
            std::vector<bool> queued(cells.size()), blocks;
            const auto index = [&](contracts::BlockPos p) {
                if (contracts::chunk_of(p) != pos || !shape_.contains_y(p.y))
                    throw std::invalid_argument("source update outside the generated column");
                return (p.y - shape_.min_y) * 256 + (p.z & 15) * 16 + (p.x & 15);
            };
            for (const auto& update : *updates) queued[index(update.pos)] = true;
            for (const auto& update : extra) {
                const auto i = index(update.pos);
                if (update.block) {
                    if (blocks.empty()) blocks.resize(cells.size());
                    if (blocks[i] || palette_[cells[i]] != update.state) continue;
                    blocks[i] = true;
                    updates->push_back(update);
                    continue;
                }
                if (queued[i] || palette_[cells[i]] != update.state) continue;
                if (!update.state.is(BlockType::water) && !is_lava(update.state))
                    throw std::invalid_argument("feature update is not a fluid");
                queued[i] = true;
                updates->push_back(update);
            }
        }
    }
    if (cache_) cache_->remember(pos, cells, *updates);
    return cells;
}

} // namespace circuit::gameplay
