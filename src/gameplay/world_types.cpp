// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <set>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/hive_resident.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/contracts/command_storage.hpp>
#include "cow_breeding.hpp"
#include "block_jobs.hpp"
#include "boat.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "attack_pace.hpp"
#include "tripwire.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/contracts/projectile.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <circuit/protocol/nbt.hpp>
#include <cmath>
#include <algorithm>
#include <bit>
#include <format>
#include <set>
#include <stdexcept>

#include <tuple>

namespace circuit::gameplay {
using contracts::ErrorCode;

bool PlayerArrow::has_data(const contracts::ComponentPatch& patch) noexcept {
    // Both releases assign ID zero to custom_data. The sorted patch
    // starts with it when present. An empty unnamed compound has two
    // bytes. Full value validation belongs to the item codec.
    const auto added = patch.added();
    return patch.protocol() == 772 && !added.empty() && added.front().type == 0 && added.front().value.size() > 2;
}

namespace {
bool detached_data(const ArrowPayload& a, const contracts::ComponentPatch& patch) noexcept {
    return a.shot && a.shot->has_origin && !a.shot->copies_data && a.shot->projectile == ItemStack{} &&
           PlayerArrow::has_data(patch) && patch.added().size() == 1 && patch.removed().empty() &&
           patch.typed() == contracts::ComponentPatch::Typed{};
}
} // namespace

std::optional<EntityTags> EntityTags::make(std::vector<std::string> names) {
    if (!contracts::valid_projectile_tags(names)) return {};
    EntityTags result;
    if (names.empty()) return result;
    result.data_ = std::make_shared<const std::vector<std::string>>(std::move(names));
    return result;
}

std::uint32_t fluid_ticks::target(BlockState state) {
    if (state.is(BlockType::water)) return state.level() == 0 && !state.flag() ? water : flowing_water;
    if (gameplay::is_lava(state)) return is_lava_source(state) ? lava : flowing_lava;
    return detail::is_bubble_column(state) || waterlogged_block(state) || detail::growth::sea_plant(state) ? water : 0;
}

std::uint32_t registry_tick_target(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return 0;
    const auto block = registry::block_of(state.registry_state());
    return block ? registry::block(*block).default_state : 0;
}

bool matches_tick_target(const ScheduledTick& tick, BlockState state) noexcept {
    return state.is(tick.block) && (!tick.registry_target || tick.registry_target == registry_tick_target(state));
}

bool valid_tick_target(const contracts::VersionBundle& bundle, TickList list, const ScheduledTick& tick) {
    if (!tick.registry_target) return true;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
    if (list == TickList::fluid)
        return (tick.block == BlockType::water && fluid_ticks::is_water(tick.registry_target)) ||
               (tick.block == BlockType::other && fluid_ticks::is_lava(tick.registry_target));
    if (list != TickList::block || tick.block != BlockType::other) return false;
    const auto block = registry::block_of(tick.registry_target);
    if (!block || registry::block(*block).default_state != tick.registry_target) return false;
    const auto name = registry::game_name(*block);
    if (registry::find_block(bundle.schema.content_release, name) != block) return false;
    return detail::block_job(BlockState::registered(tick.registry_target), true) != detail::BlockJob::none;
}

bool is_passive_spawner(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    return id && registry::game_name(*id) == "spawner" && registry::block(*id).default_state == state.registry_state();
}

bool BlockEntity::valid_jukebox() const {
    if (!jukebox_ticks) return true;
    if (*jukebox_ticks < -1 || slots.size() != 1) return false;
    const auto& disc = slots.front();
    if (disc.empty()) {
        if (playing() || disc != ItemStack{}) return false;
    } else if (!items::valid(disc.item) || disc.count != 1 || !items::valid_damage(disc)) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.slots = slots;
    canonical.jukebox_ticks = jukebox_ticks;
    canonical.components = components;
    return *this == canonical;
}

bool heart_block(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    return id && registry::game_name(*id) == "creaking_heart";
}

bool BlockEntity::valid_heart() const {
    if (!heart) return true;
    if (!heart->valid()) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.heart = heart;
    return *this == canonical;
}

bool hive_block(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "bee_nest" || name == "beehive";
}

bool BlockEntity::valid_hive() const {
    if (!hive) return true;
    if (!hive_resident::valid(*hive)) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.hive = hive;
    canonical.components = components;
    return *this == canonical;
}

bool brushable(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "suspicious_sand" || name == "suspicious_gravel";
}

bool answers_click(BlockState state) {
    const auto raw = physics::registry_state_of(state);
    const auto id = raw ? registry::block_of(*raw) : std::nullopt;
    if (!id) return true;
    const auto name = registry::game_name(*id);
    if (name.starts_with("iron_") && (name.ends_with("door"))) return false;
    for (const std::string_view end : {"door", "_fence_gate", "_button", "_bed", "shulker_box", "_sign", "command_block", "chest", "furnace",
                                       "cake", "anvil", "_table", "hopper", "dropper", "dispenser", "redstone_ore"})
        if (name.ends_with(end)) return true;
    if (name.starts_with("potted_")) return true;
    static constexpr std::array<std::string_view, 29> others{
        "barrel", "beacon", "bell", "brewing_stand", "cave_vines", "cave_vines_plant", "chiseled_bookshelf", "comparator", "composter", "crafter",
        "daylight_detector", "decorated_pot", "dragon_egg", "flower_pot", "grindstone", "jigsaw", "jukebox", "lectern", "lever", "loom", "note_block",
        "redstone_wire", "repeater", "respawn_anchor", "smoker", "stonecutter", "structure_block", "sweet_berry_bush", "test_block"};
    return std::ranges::find(others, name) != others.end() || name == "test_instance_block";
}

bool BlockEntity::valid_treasure() const {
    if (!treasure) return true;
    if (!treasure->valid()) return false;
    const auto& stack = treasure->item;
    if (!stack.empty() && (!items::valid(stack.item) || stack.count > items::most_held(stack) ||
                           !items::valid_damage(stack))) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.treasure = treasure;
    canonical.components = components;
    return *this == canonical;
}

bool BlockEntity::valid_pot() const {
    if (!pot_sherds) return true;
    if (slots.size() != 1 || !std::ranges::all_of(*pot_sherds, [](auto i) { return items::valid(i); }))
        return false;
    const auto& stack = slots.front();
    if (stack.empty()) {
        if (stack != ItemStack{}) return false;
    } else if (!items::valid(stack.item) || stack.count > items::most_held(stack) ||
               !items::valid_damage(stack)) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.slots = slots;
    canonical.pot_sherds = pot_sherds;
    if (loot && (!stack.empty() || loot.table != DeferredLoot::Table::named ||
                 !contracts::valid_storage_id(loot.key) || loot.key == DeferredLoot::bonus_name)) return false;
    canonical.loot = loot;
    canonical.components = components;
    return *this == canonical;
}

bool BlockEntity::valid_program() const {
    if (!program) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.program = program;
    return command_cell::valid_memory(*program) && *this == canonical;
}

bool BlockEntity::valid_editor() const {
    if (!editor) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.editor = editor;
    canonical.components = components;
    return editor.valid() && *this == canonical;
}

bool BlockEntity::valid_trial() const {
    if (!trial) return true;
    if (!trial.valid()) return false;
    const auto valid = [](const contracts::ItemStack& s) {
        return items::valid(s.item) && s.count <= items::most_held(s) && items::valid_damage(s);
    };
    if (const auto* vault = trial.vault()) {
        if ((!vault->key.empty() && !valid(vault->key)) || (!vault->display.empty() && !valid(vault->display)) ||
            !std::ranges::all_of(vault->pending, valid)) return false;
    } else for (const auto& row : trial.spawner()->items) if (!valid(row.data)) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.trial = trial;
    return *this == canonical;
}

bool BlockEntity::valid_conduit() const {
    if (!conduit) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.conduit = conduit;
    canonical.components = components;
    return *this == canonical;
}

bool BlockEntity::valid_gateway() const {
    if (!gateway) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.gateway = gateway;
    return gateway->valid() && *this == canonical;
}

bool BlockEntity::valid_catalyst() const {
    if (!catalyst) return true;
    if (catalyst->size() > 32) return false;
    for (const auto& cursor : *catalyst)
        if (!contracts::within_border(cursor.pos) || cursor.pos.y < -4096 || cursor.pos.y >= 4096 ||
            !cursor.charge || cursor.charge > 1000 || (cursor.faces && *cursor.faces >= 64)) return false;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.catalyst = catalyst;
    return *this == canonical;
}

bool BlockEntity::valid_shrieker() const {
    if (!shrieker) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.shrieker = shrieker;
    return shrieker->valid() && *this == canonical;
}

bool BlockEntity::valid_sensor() const {
    if (!sensor) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.sensor = sensor;
    canonical.components = components;
    return sensor->valid() && *this == canonical;
}

bool BlockEntity::valid_sign() const {
    if (!sign) return true;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.sign = sign;
    canonical.components = components;
    return sign->valid() && *this == canonical;
}

bool BlockEntity::valid_campfire() const {
    if (!campfire) return true;
    if (slots.size() != 4) return false;
    for (const auto& stack : slots) {
        if (stack.empty()) {
            if (stack != ItemStack{}) return false;
        } else if (!items::valid(stack.item) || stack.count > items::most_held(stack) ||
                   !items::valid_damage(stack)) return false;
    }
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.slots = slots;
    canonical.campfire = campfire;
    canonical.components = components;
    return *this == canonical;
}

bool BlockEntity::valid_loot() const {
    if (!loot) return !loot.seed && loot.key.empty();
    if (loot.table == DeferredLoot::Table::spawn_bonus_chest) {
        if (!loot.key.empty() || kind != BlockType::chest) return false;
    } else if (loot.table == DeferredLoot::Table::named) {
        if (!contracts::valid_storage_id(loot.key) || loot.key == DeferredLoot::bonus_name ||
            (kind != BlockType::chest && kind != BlockType::barrel && kind != BlockType::dispenser &&
             kind != BlockType::hopper && kind != BlockType::shulker_box && !pot_sherds)) return false;
    } else return false;
    if (pot_sherds) return valid_pot();
    if (slots.size() != container_size(kind) ||
        !std::ranges::all_of(slots, [](const auto& stack) { return stack == ItemStack{}; })) return false;
    BlockEntity canonical{};
    canonical.kind = kind;
    canonical.order = order;
    canonical.slots.resize(container_size(kind));
    if (kind == BlockType::hopper) {
        canonical.cooldown = cooldown;
        canonical.ticked = ticked;
    }
    canonical.loot = loot;
    canonical.components = components;
    return *this == canonical;
}

bool BlockEntity::bound_to(BlockState state) const {
    if (loot)
        return state.is(kind) && (!pot_sherds || is_decorated_pot(state)) &&
               (loot.table != DeferredLoot::Table::spawn_bonus_chest || state.variant() == 0);
    if (heart) return heart_block(state);
    if (hive) return hive_block(state);
    if (treasure) return brushable(state);
    if (trial) return trial_cell::matches(state, trial);
    if (conduit) return conduit::block(state);
    if (program) return command_cell::mode(state).has_value();
    if (editor) return editor_cell::matches(state, editor);
    if (gateway) return gateway::block(state);
    if (catalyst) return catalyst::block(state);
    if (shrieker) return vibration::shrieker(state);
    if (sensor) return vibration::sensor(state) && vibration::calibrated(state) == sensor->calibrated;
    if (sign) return is_sign(state) && hanging_sign(state) == sign->hanging;
    if (campfire) return is_campfire(state);
    if (pot_sherds) return is_decorated_pot(state);
    return jukebox_matches(state, *this);
}

bool LevelDump::valid_bound_inventories(bool detached, bool borrowed) const {
    std::map<BlockPos, const BlockEntity*> boxes;
    std::set<std::uint64_t> orders;
    for (const auto& [pos, be] : block_entities) {
        if (!be.valid_editor() || !be.valid_heart() || !be.valid_hive() || !be.valid_treasure() || !be.valid_loot() || !be.valid_pot() || !be.valid_campfire() || !be.valid_sign() || !be.valid_sensor() || !be.valid_shrieker() || !be.valid_catalyst() || !be.valid_gateway() || !be.valid_trial() || !be.valid_conduit() || !be.valid_program()) return false;
        if (!be.bound_inventory() && !be.loot) continue;
        if (!be.valid_jukebox() || !contracts::within_border(pos) ||
            (!detached && be.order >= next_block_entity_order) ||
            !boxes.emplace(pos, &be).second || !orders.insert(be.order).second) return false;
    }
    if (boxes.empty()) return true;
    for (const auto& [pos, be] : block_entities)
        if (!be.bound_inventory() && !be.loot && (boxes.contains(pos) || orders.contains(be.order))) return false;
    if (borrowed) return true;
    for (const auto& [pos, raw] : blocks) {
        auto it = boxes.find(pos);
        if (it == boxes.end()) continue;
        const auto state = BlockState::decode(raw);
        if (!it->second || !state || !it->second->bound_to(*state)) return false;
        it->second = nullptr;
    }
    return std::ranges::none_of(boxes, [](const auto& entry) { return entry.second; });
}

bool spawner_supports(const contracts::trial::Spawn& spawn) noexcept {
    const auto kind = spawner_kind(spawn.id);
    if (!kind) return false;
    const Entity body{*kind};
    const bool animal = animal_species(*kind).has_value();
    if ((spawn.size && !body.slime_family()) || (spawn.baby && !body.zombie_family() && !animal) ||
        (!spawn.equipment.empty() && !body.undead_family())) return false;
    // The walking animals and the endermite have no such switches.
    return (!animal && *kind != EntityKind::endermite) ||
           (!spawn.no_ai && !spawn.no_gravity && !spawn.persistent && !spawn.silent);
}

bool BlockEntity::valid_spawner() const {
    if (!spawner) return !plan;
    BlockEntity canonical{};
    canonical.kind = BlockType::other;
    canonical.order = order;
    canonical.spawner = spawner;
    canonical.plan = plan;
    if (!spawner->valid() || *this != canonical) return false;
    if (!plan) return true;
    if (!plan->valid()) return false;
    // Before the first draw the target is that of the first candidate.
    const auto& target = plan->drawn() ? plan->current.creature : plan->potentials.front().data.creature;
    return (spawner_kind(*spawner) == spawner_kind(target.id) && spawner_supports(target) &&
                     std::ranges::all_of(plan->potentials, [](const auto& row) { return spawner_supports(row.data.creature); }));
}

bool LevelDump::valid_spawners(bool detached, bool borrowed) const {
    std::map<BlockPos, bool> cages;
    std::set<std::uint64_t> orders;
    for (const auto& [pos, be] : block_entities) {
        if (!be.spawner) continue;
        if (!be.valid_spawner() || !contracts::within_border(pos) || (!detached && be.order >= next_block_entity_order) ||
            !cages.emplace(pos, false).second || !orders.insert(be.order).second) return false;
    }
    if (cages.empty()) return true;
    for (const auto& [pos, be] : block_entities)
        if (!be.spawner && (cages.contains(pos) || orders.contains(be.order))) return false;
    if (borrowed) return true;
    for (const auto& [pos, raw] : blocks) {
        const auto it = cages.find(pos);
        if (it == cages.end()) continue;
        const auto state = BlockState::decode(raw);
        if (it->second || !state || !is_passive_spawner(*state)) return false;
        it->second = true;
    }
    return std::ranges::all_of(cages, [](const auto& entry) { return entry.second; });
}

// Snapshots assembled from columns need not yet be in position order.
bool LevelDump::pending_hoppers_have_blocks() const {
    std::set<BlockPos> pending;
    for (const auto& [pos, be] : block_entities)
        if (be.cooldown < 0 && !pending.insert(pos).second) return false;
    for (const auto& [pos, raw] : blocks) {
        if (pending.empty()) break;
        if (!pending.erase(pos)) continue;
        const auto state = BlockState::decode(raw);
        if (!state || !state->is(BlockType::hopper)) return false;
    }
    return pending.empty();
}

namespace {
// Every chunk a ticket loads must stay within the border, checked at full width.
contracts::Result<void> check_reach(ChunkPos center, std::int64_t reach) {
    const std::int64_t limit = contracts::world_border / 16;
    const std::int64_t x = center.x, z = center.z;
    if (x - reach < -limit || x + reach >= limit || z - reach < -limit || z + reach >= limit)
        return std::unexpected(ErrorCode::out_of_bounds);
    return {};
}
} // namespace

contracts::Result<void> TicketSet::add(const contracts::AddTicket& command, contracts::DimensionId dimension, Tick now,
                                       const contracts::RuleLimits& limits) {
    if (tickets_.contains(command.ticket)) return std::unexpected(ErrorCode::duplicate_ticket);
    if (static_cast<std::uint8_t>(command.type) >= contracts::ticket_type_count || command.level > 44
        || (command.lifetime != 0 && now > UINT64_MAX - command.lifetime))
        return std::unexpected(ErrorCode::invalid_argument);
    Ticket t{command.ticket, command.center, command.radius, command.type, command.level,
             command.lifetime == 0 ? Tick{0} : now + command.lifetime, dimension};
    if (auto ok = restore(t, limits); !ok) return ok;
    return {};
}

contracts::Result<void> TicketSet::restore(const Ticket& t, const contracts::RuleLimits& limits) {
    if (tickets_.contains(t.id)) return std::unexpected(ErrorCode::duplicate_ticket);
    if (static_cast<std::uint8_t>(t.type) >= contracts::ticket_type_count || t.level > 44)
        return std::unexpected(ErrorCode::invalid_argument);
    if (t.radius > limits.max_ticket_radius || t.reach() > limits.max_load_radius) return std::unexpected(ErrorCode::out_of_bounds);
    if (auto ok = check_reach(t.center, t.reach()); !ok) return ok;
    tickets_.emplace(t.id, t);
    return {};
}

bool TicketSet::hold_pearl(ChunkPos center, contracts::DimensionId level, Tick now, const contracts::RuleLimits& limits) {
    // First observed on the turn that enters the chunk and still
    // active forty turns later. Expiration runs before the next turn.
    constexpr std::uint8_t active = 31;
    constexpr std::uint32_t lifetime = 41;
    constexpr auto type = contracts::TicketType::ender_pearl;
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(level)) || now > UINT64_MAX - lifetime) return false;
    // The spawn ticket is 1. Share the allocator range used by portals.
    std::uint32_t free = 2;
    for (auto& [id, t] : tickets_) {
        if (t.dimension == level && t.center == center && t.type == type && t.level == active && !t.radius) {
            if (t.expires) t.expires = std::max(t.expires, now + lifetime);
            return true;
        }
        if (id == free) {
            if (free == UINT32_MAX) return false;
            ++free;
        }
    }
    return add({free, center, 0, type, active, lifetime}, level, now, limits).has_value();
}

contracts::Result<void> TicketSet::remove(std::uint32_t id) {
    if (tickets_.erase(id) == 0) return std::unexpected(ErrorCode::unknown_ticket);
    return {};
}

contracts::Result<void> check_game_rule(const contracts::VersionBundle& bundle, const contracts::SetGameRule& rule,
                                      bool minecarts) {
    const auto* known = bundle.schema.game_rule(rule.name);
    if (!known || !game_rule_enabled(*known, minecarts)) return std::unexpected(ErrorCode::invalid_argument);
    if (known->type == contracts::GameRuleType::boolean && rule.value != 0 && rule.value != 1)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto range = game_rule_range(rule.name);
    if (rule.value < range.min || rule.value > range.max || rule.value > rule_work_limit(rule.name))
        return std::unexpected(ErrorCode::out_of_bounds);
    return {};
}

GameRuleRange game_rule_range(std::string_view name) noexcept {
    if (name == "spawnChunkRadius") return {0, 32};
    if (name == "minecartMaxSpeed") return {1, 1000};
    return {};
}

void set_game_rule(const contracts::VersionBundle& bundle, std::map<std::string, std::int32_t>& set, const contracts::SetGameRule& rule) {
    const auto* known = bundle.schema.game_rule(rule.name);
    if (known && known->default_value == rule.value) set.erase(rule.name);
    else set[rule.name] = rule.value;
}

std::int32_t game_rule_value(const contracts::VersionBundle& bundle, const std::map<std::string, std::int32_t>& set,
                             std::string_view name) {
    if (const auto it = set.find(std::string(name)); it != set.end()) return it->second;
    const auto* known = bundle.schema.game_rule(name);
    return known ? known->default_value : 0;
}

std::vector<std::uint32_t> TicketSet::expire(Tick now, contracts::DimensionId dimension) {
    std::vector<std::uint32_t> out;
    for (auto it = tickets_.begin(); it != tickets_.end();) {
        if (it->second.dimension == dimension && it->second.expires != 0 && it->second.expires <= now) {
            out.push_back(it->first);
            it = tickets_.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

std::map<contracts::ChunkKey, ChunkLevels> TicketSet::levels(std::optional<contracts::DimensionId> only) const {
    std::map<contracts::ChunkKey, ChunkLevels> out;
    for (const auto& [id, t] : tickets_) {
        if (only && t.dimension != *only) continue;
        const std::int32_t reach = t.reach();
        for (std::int32_t dx = -reach; dx <= reach; ++dx)
            for (std::int32_t dz = -reach; dz <= reach; ++dz) {
                const ChunkPos c{t.center.x + dx, t.center.z + dz};
                const auto beyond = std::max(0, contracts::chebyshev_distance(c, t.center) - std::int32_t{t.radius});
                const auto level = static_cast<std::uint8_t>(std::min<std::int32_t>(t.level + beyond, contracts::unloaded_level));
                auto& slot = out[{t.dimension, c}];
                if (t.loads()) slot.load = std::min(slot.load, level);
                if (t.simulates()) slot.simulation = std::min(slot.simulation, level);
            }
    }
    // Simulation applies to the chunks that are loaded, and runs only what
    // their load level allows as well.
    std::erase_if(out, [](const auto& e) { return e.second.load >= contracts::unloaded_level; });
    for (auto& [key, l] : out) l.simulation = std::max(l.simulation, l.load);
    return out;
}

bool TicketSet::keeps_active(contracts::DimensionId dimension) const {
    return std::ranges::any_of(tickets_, [&](const auto& e) {
        return e.second.dimension == dimension && e.second.type == contracts::TicketType::forced;
    });
}

std::vector<Ticket> TicketSet::list() const {
    std::vector<Ticket> out;
    for (const auto& [id, t] : tickets_) out.push_back(t);
    return out;
}

const LevelDump& WorldDump::level(contracts::DimensionId dimension) const& {
    static const auto empty = [](contracts::DimensionId d) {
        LevelDump l;
        l.dimension = d;
        return l;
    };
    static const LevelDump empty_overworld = empty(contracts::DimensionId::overworld),
                           empty_nether = empty(contracts::DimensionId::the_nether), empty_end = empty(contracts::DimensionId::the_end);
    for (const auto& l : levels)
        if (l.dimension == dimension) return l;
    return dimension == contracts::DimensionId::the_nether ? empty_nether
         : dimension == contracts::DimensionId::the_end    ? empty_end
                                                           : empty_overworld;
}

LevelDump& WorldDump::level(contracts::DimensionId dimension) & {
    const auto it = std::ranges::lower_bound(levels, dimension, {}, &LevelDump::dimension);
    if (it != levels.end() && it->dimension == dimension) return *it;
    LevelDump fresh;
    fresh.dimension = dimension;
    return *levels.insert(it, std::move(fresh));
}

std::size_t count_turn_offs(TurnOffs& column, BlockPos pos, Tick since, bool add, Tick now) {
    std::erase_if(column, [&](const auto& t) { return t.second < since; });
    if (add) column.emplace_back(pos, now);
    return static_cast<std::size_t>(std::ranges::count(column, pos, &TurnOffs::value_type::first));
}

void canonicalize(WorldDump& d) {
    std::erase_if(d.levels, [](const LevelDump& l) {
        return l.chunks.empty() && l.presences.empty() && !l.last_active &&
               l.sequences.empty() && l.pending_structures.empty();
    });
    std::ranges::sort(d.levels, {}, &LevelDump::dimension);
    for (auto& l : d.levels) {
        std::ranges::sort(l.chunks, {}, &LevelDump::Chunk::pos);
        std::ranges::sort(l.blocks, {}, [](const auto& b) { return b.first; });
        std::ranges::sort(l.block_entities, {}, [](const auto& b) { return b.first; });
        std::ranges::sort(l.entities, {}, &Entity::id);
        std::ranges::sort(l.ticks, [](const LevelDump::PendingTick& a, const LevelDump::PendingTick& b) {
            if (a.list != b.list) return a.list < b.list;
            return tick_before(a.tick, b.tick);
        });
        std::ranges::sort(l.turn_offs);
        std::ranges::sort(l.presences, {}, &Presence::player);
    }
    std::ranges::sort(d.tickets, {}, &Ticket::id);
    std::erase_if(d.players, [](const PlayerInventory& p) { return p.empty(); });
    std::ranges::sort(d.players, {}, &PlayerInventory::player);
    std::ranges::sort(d.maps, {}, &MapData::id);
}

std::string_view entity_kind_name(EntityKind kind) noexcept {
    const auto* descriptor = entity_descriptor(kind);
    return descriptor ? descriptor->wire_type : "?";
}

std::string_view entity_type_name(EntityKind kind, std::uint64_t payload) noexcept {
    if (kind == EntityKind::boat && payload < boat_types.size()) return boat_types[payload];
    if (kind == EntityKind::boat && payload < boat_types.size() + chest_boat_types.size())
        return chest_boat_types[payload - boat_types.size()];
    return entity_kind_name(kind);
}

namespace {
std::string pos_text(BlockPos p) { return std::format("({},{},{})", p.x, p.y, p.z); }
std::string chunk_text(ChunkPos c) { return std::format("[{},{}]", c.x, c.z); }
std::string text(const LevelDump::Chunk& c) {
    auto out = std::format("chunk {} gen={} status={} load={} simulation={} saved_at={} resumes={}", chunk_text(c.pos), c.generation,
                           static_cast<int>(c.level), c.load, c.simulation, c.saved_at, c.resumes);
    if (c.inhabited_time) out += std::format(" inhabited_time={}", c.inhabited_time);
    if (c.structures) out += std::format(" structures={:#x}", c.structures.digest());
    return out;
}
std::string text(const std::pair<BlockPos, std::uint32_t>& b) { return std::format("block {} state={:#x}", pos_text(b.first), b.second); }
std::string text(const std::pair<BlockPos, BlockEntity>& b) {
    std::string slots;
    for (const auto& s : b.second.slots) slots += std::format("{}x{} ", s.item, s.count);
    return std::format("block_entity {} kind={} order={} cooldown={} signal={} moving={:#x} progress={} motion={} lit={}/{} cook={}/{} "
                       "disabled={:#x} crafting={} beacon={}/{}/{}/{} slots=[{}]",
                       pos_text(b.first), static_cast<int>(b.second.kind), b.second.order, b.second.cooldown,
                       b.second.signal, b.second.moving, b.second.progress, b.second.motion, b.second.lit_time, b.second.lit_total,
                       b.second.cook_time, b.second.cook_total, b.second.disabled, b.second.crafting_ticks, b.second.levels,
                       b.second.primary, b.second.secondary, b.second.beam, slots);
}
std::string text(const Entity& e) {
    const auto fields = e.fields();
    auto result = std::format("entity {} {} uuid={:016x}{:016x} pos=({},{},{}) vel=({},{},{}) ticks={} stack={}x{}/{} age={} last_tick={} ground={} pickup_delay={} "
                       "returns={} carried={:#x} fall_time={} fuse={} health={} in_ground={} life={} fire={} variant={} status={} last_dy={} in_water={} piston_tick={} piston_push=({},{},{}) yaw={} flipped={} fall_distance={} "
                       "experience={}x{} own_random={}:{:#x} item_rotation=({},{})",
                       e.id.value, entity_kind_name(e.kind), e.uuid.high, e.uuid.low, e.position.x, e.position.y, e.position.z, e.velocity.x, e.velocity.y,
                       e.velocity.z, e.tick_count, fields.stack.item, fields.stack.count, fields.stack.damage, fields.age, e.last_tick, e.on_ground,
                       fields.pickup_delay, e.returns, fields.carried.raw(), fields.fall_time, fields.fuse, fields.health, fields.in_ground, fields.life, fields.fire, fields.variant, fields.status, fields.last_dy, fields.in_water, e.piston_tick,
                       e.piston_push.x, e.piston_push.y, e.piston_push.z, fields.yaw, fields.flipped, e.fall_distance, fields.experience, fields.orbs,
                       e.seeded, e.own_random, fields.item_rotation.yaw, fields.item_rotation.pitch);
    if (fields.lit_by != entity::Uuid{}) result += " lit_by=" + fields.lit_by.text();
    if (e.voice) result += std::format(" voice={}", e.voice);
    for (const auto& s : e.aboard.read().seats)
        result += std::format(" aboard={}:{}/{}", s.player.hi, s.player.lo, s.creature.value);
    if (const auto& visit = e.egg_visit; visit.stage != EggVisit::Stage::none)
        result += std::format(" eggs={}:{} {} {} turns={} steps={}", std::to_underlying(visit.stage), visit.nest.x, visit.nest.y, visit.nest.z, visit.turns, visit.steps);
    if (const auto& more = e.extras.read(); more.active()) result += std::format(" extras={}", more.flags);
    for (const auto* a : {fields.zombie ? &fields.zombie->activity : nullptr, fields.skeleton ? &fields.skeleton->activity : nullptr,
                          fields.endermite ? &fields.endermite->activity : nullptr, fields.spider ? &fields.spider->activity : nullptr,
                          fields.creeper ? &fields.creeper->activity : nullptr})
        if (a && a->victim != entity::Uuid{}) result += std::format(" victim={:016x}{:016x}", a->victim.high, a->victim.low);
    if (fields.hull.present()) {
        const auto& b = fields.hull;
        result += std::format(" boat={} flags={}{}{}{}{}{}", b.pitch, b.invulnerable, b.silent,
                              b.glowing, b.no_gravity, b.name_visible, b.fresh_fire);
    }
    if (fields.ride.active()) {
        const auto& r = fields.ride;
        result += std::format(" paddles={}/{}/{} under={}", r.paddles, r.strokes[0], r.strokes[1], r.submerged);
        for (const auto& s : r.seats)
            result += std::format(" seat={}:{}/{}", s.player.hi, s.player.lo, s.creature.value);
    }
    if (const auto& load = fields.cart) {
        result += std::format(" cart={} disabled={} reversed={} hurt={} damage={} name={}",
                              static_cast<unsigned>(load->type), load->disabled, load->reversed,
                              load->hurt, load->damage, load->name.hash());
        for (const auto& item : load->slots)
            result += std::format(" cargo={}:{}", contracts::pack_stack(item), item.components.hash());
        if (const auto* drive = std::get_if<contracts::FurnaceCart>(&load->device))
            result += std::format(" fuel={} push={}/{}/{} burning={}", drive->fuel,
                drive->push_x, drive->push_y, drive->push_z, drive->burning);
        if (const auto* explosive = std::get_if<contracts::ExplosiveCart>(&load->device))
            result += std::format(" fuse={} power={} speed={}", explosive->fuse, explosive->power, explosive->speed_factor);
        if (const auto* program = std::get_if<contracts::CommandCart>(&load->device))
            result += std::format(" command_cart delay={} success={} last={}", program->wait,
                                  program->program->success, program->program->last);
        if (const auto& cage = load->cage)
            result += std::format(" cage={}/{}/{}/{}/{}/{}/{}/{}", cage->code(), cage->delay,
                cage->min_delay, cage->max_delay, cage->count, cage->nearby, cage->activation_range, cage->spawn_range);
    }
    if (e.air != damage::max_air) result += std::format(" air={}", e.air);
    if (e.frozen_ticks) result += std::format(" frozen={}", e.frozen_ticks);
    if (e.contact.present()) result += std::format(" drag={} frost_modifier={}", static_cast<unsigned>(e.contact.drag),
                                                  e.contact.frost_modifier);
    for (const auto& tag : fields.tags()) {
        result += " tag=";
        for (unsigned char c : tag) result += std::format("{:02x}", c);
    }
    if (const auto& f = fields.fishing)
        result += std::format(" line={}:{} state={} target={}:{}:{} time={}/{}/{} ground={} dry={} open={} submerged={}",
                              f->owner.hi, f->owner.lo, static_cast<unsigned>(f->state), f->target.value,
                              f->target_player.hi, f->target_player.lo, f->wait, f->approach, f->nibble,
                              f->ground_ticks, f->out_of_water, f->open_water, f->submerged);
    if (const auto& f = fields.fireball)
        result += std::format(" fireball owner={}:{} acceleration={} power={} yaw={} pitch={} fire={} launched={} left={} wet={} item={}:{}",
            f->owner.high, f->owner.low, f->acceleration, f->power, f->yaw, f->pitch, f->fire, f->launched,
            f->left_owner, f->in_water, contracts::pack_stack(f->item), f->item.components.hash());
    if (const auto& j = fields.exhibit) {
        const auto& a = j->object;
        result += std::format(" display={}x{} flags={} state={} item={} attachment={}",
                             a.width,a.height,a.flags,a.state,a.item.item,a.attachment.bytes().size());
    }
    if (const auto& j = fields.hanging) {
        const auto& a = j->object;
        result += std::format(" wall cell={},{},{} facing={} variant={} rotation={} item={}",
            a.cell.x,a.cell.y,a.cell.z,std::to_underlying(a.face),a.variant,a.rotation,a.item.item);
    }
    if (const auto& j = fields.fangs)
        result += std::format(" fangs owner={}:{} warmup={} active={}", j->owner.high, j->owner.low, j->warmup, j->active);
    if (const auto& o = fields.eye)
        result += std::format(" eye={} patch={} aim={}/{}/{} return={}",contracts::pack_stack(o->item),
                             o->item.components.hash(),o->aim.x,o->aim.y,o->aim.z,o->survives);
    if (const auto& o = fields.ominous_item)
        result += std::format(" omen item={} patch={} after={}", contracts::pack_stack(o->item), o->item.components.hash(), o->after);
    if (fields.splash_lingering) result += " lingering";
    if (const auto& c = fields.area_cloud; c && c->lingering()) {
        const auto& dose = c->potion.read();
        result += std::format(" lingering owner={}:{} color={} patch={}", dose.owner.hi, dose.owner.lo,
                              dose.color, dose.potion.components.hash());
    }
    if (const auto& c = fields.area_cloud; c && c->dragon_breath())
        result += std::format(" breath={} owner={}:{}", unsigned(c->dragon_mode), c->dragon_owner.high, c->dragon_owner.low);
    if (const auto& c = fields.area_cloud)
        result += std::format(" cloud age={} radius={} effects={} victims={}",
                              c->age, c->radius, c->effects.size(), c->victims.size());
    if (const auto& m = fields.mob)
        result += std::format(" ground hp={} cooldown={} wake={} made={} anger={} victim={}:{}",
                              m->health, m->activity.attack_delay, m->wake_ticks, m->player_created,
                              m->anger_time, m->victim.high, m->victim.low);
    if (const auto& m = fields.mob; m && e.kind == EntityKind::cat) {
        const auto& c = m->cat().profile;
        result += std::format(" cat variant={} collar={} tamed={} sitting={} age={} love={}",
                              static_cast<unsigned>(c.variant), c.collar, c.owner.has_value(), c.sitting, c.age, c.in_love);
    }
    if (e.village_family()) {
        const auto& state = e.resident();
        const auto& data = state.profile.data;
        result += std::format(" villager type={} profession={} level={} xp={} offers={} age={} curing={}",
                              std::to_underlying(data.type), std::to_underlying(data.job), data.level, data.xp,
                              state.profile.offers.size(), state.age, state.curing);
    }
    if (const auto& m = fields.mob; m && e.kind == EntityKind::breeze) {
        const auto& a = m->breeze();
        result += std::format(" breeze jumping={} inhale={} shoot={} charge={} recover={} slide={}",
                              a.landing.has_value(), a.inhaling, a.shoot, a.charging, a.recovering, a.sliding);
    }
    if (const auto& m = fields.mob; m && e.kind == EntityKind::witch) {
        const auto& w = m->witch();
        result += std::format(" witch raid={} drink={} remaining={} next={} seen={}",
                              w.can_join_raid, static_cast<unsigned>(w.drink), w.remaining, w.next_throw, w.seen);
    }
    if (const auto& m = fields.mob; m && e.fire_mob()) {
        const auto& a = m->airborne();
        result += std::format(" flight power={} charge={} volley={} delay={} steering={}",
                              a.power, a.charge, a.volley, a.next_shot, a.move_delay);
    }
    if (const auto& m = fields.mob; m && fields.mob_type == EntityKind::warden) {
        const auto& w = m->warden.read();
        result += std::format(" warden={} remaining={} dig={} sonic={} anger={} suspects={} listening={}",
                              std::to_underlying(w.action), w.action_ticks, w.dig_cooldown, w.sonic_cooldown,
                              w.visible_anger, w.suspects.size(), w.pending.has_value());
    }
    if (const auto& m = fields.mob; m && fields.mob_type == EntityKind::enderman)
        result += std::format(" carried={} gaze={} chase={} stared={} aggressive={} restored_hurt={}", m->enderman.carried.raw(),
                              m->enderman.gaze_ticks, m->enderman.chase_ticks, m->enderman.stared, m->enderman.aggressive,
                              m->enderman.restored_hurt);
    if (const auto& m = fields.mob; m && m->slime.size)
        result += std::format(" size={} jump={} turn={} landed={}", m->slime.size, m->slime.jump_delay,
                              m->slime.turn_delay, m->slime.was_on_ground);
    if (const auto& m = fields.spider)
        result += std::format(" spider hp={} climb={} cooldown={}", m->health, m->climbing, m->activity.attack_delay);
    if (const auto& c = fields.creeper)
        result += std::format(" creeper hp={} fuse={} progress={} direction={} radius={} powered={} ignited={}",
                              c->health, c->fuse, c->swell, c->swell_dir, c->explosion_radius, c->powered, c->ignited);
    if (const auto& fish = fields.fish)
        result += std::format(" fish hp={} variant={} puff={} from_bucket={} fire={}", fish->health, fish->variant,
                              fish->puff, fish->from_bucket, fish->fire);
    if (fields.fish && fields.fish->activity.present()) {
        const auto& m = fields.fish->activity;
        result += std::format(" swimming={} leader={} goal=({},{},{}) via=({},{},{}) speed={} path={} retry={} school={}",
                              static_cast<unsigned>(m.goal), m.leader.value, m.target.x, m.target.y, m.target.z,
                              m.waypoint.x, m.waypoint.y, m.waypoint.z, m.speed, m.path_ticks, m.repath_ticks, m.school_delay);
    }
    if (const auto& entry = fields.dragon) {
        const auto& dragon = entry->read();
        result += std::format(" dragon phase={} hp={} rotation={},{} death={} target={},{}", unsigned(dragon.phase),
                              dragon.health, dragon.yaw, dragon.pitch, dragon.death_ticks, dragon.target.hi, dragon.target.lo);
    }
    if (const auto& gem = fields.crystal) {
        result += std::format(" crystal bottom={} invulnerable={} rotation={},{}", gem->bottom, gem->invulnerable,
                              gem->yaw, gem->pitch);
        if (gem->beam) result += std::format(" beam={},{},{}", gem->beam->x, gem->beam->y, gem->beam->z);
    }
    if (const auto& bolt = fields.lightning)
        result += std::format(" lightning={}:{} yaw={}{}", bolt->life, bolt->flashes, bolt->yaw,
                              bolt->visual ? " visual" : "");
    if (const auto& t = fields.trident) {
        result += std::format(" trident={}:{} mob_owner={}:{} stack={} components={} impact={} life={} fire={}"
                              " rotation=({},{}) shake={} pickup={} embedded={} left_owner={} in_ground={} dealt={} launched={} returning={}",
                              t->owner.hi, t->owner.lo, t->mob_owner.high, t->mob_owner.low, contracts::pack_stack(t->projectile),
                              t->projectile.components.hash(), t->last_impact.raw(), t->life, t->fire, t->yaw, t->pitch,
                              t->shake, t->pickup, t->embedded_ticks, t->left_owner, t->in_ground, t->dealt_damage, t->launched, t->returning);
        if (t->ownerless) result += " ownerless";
        for (const auto& tag : t->tags.values()) {
            result += " tag=";
            for (unsigned char c : tag) result += std::format("{:02x}", c);
        }
    }
    if (const auto& r = fields.rocket) {
        result += std::format(" rocket={}:{} count={} components={} angled={} left_owner={} rotation=({},{}) life={}/{} explosions={}",
                              r->owner.hi, r->owner.lo, r->projectile.count, r->projectile.components.hash(), r->angled,
                              r->left_owner, r->yaw, r->pitch, r->life, r->lifetime, r->explosions);
        if (r->attached) result += " attached";
        if (r->launch) result += std::format(" launched={} fire={}", r->launch->launched, r->launch->fire);
    }
    if (const auto& route = fields.roam)
        result += std::format(" roam={} since={} heading={}", pos_text(route->goal), route->started, route->heading);
    if (e.has_ground_body() && e.hostile_mob().spawn_guard)
        result += std::format(" spawn_guard={}", e.hostile_mob().spawn_guard);
    if (e.undead_family() && e.undead().archived()) {
        result += std::format(" cooled={} spawn_guard={} attributes=", e.undead().cooled, e.undead().spawn_guard);
        for (const auto id : e.undead().attributes) if (id) result += std::to_string(id);
    }
    if (e.undead_family() && e.undead().arrival())
        result += std::format(" arrival={}", e.undead().arrival());
    if (const auto& link = fields.leash) {
        result += std::format(" leash={} home={} missing={} fence_age={}",
                              link->fence ? pos_text(*link->fence) : link->holder.text(),
                              link->home ? pos_text(*link->home) : "-", link->missing, link->fence_age);
    }
    for (const auto& a : fields.attributes.entries()) {
        result += std::format(" {}={}[", contracts::attribute_name(a.key), a.base ? std::format("{}", *a.base) : "own");
        for (const auto& m : a.modifiers)
            result += std::format("{}{}:{}:{}", &m == a.modifiers.data() ? "" : " ", m.derived ? "~" + m.id : m.id,
                                  m.amount, std::to_underlying(m.operation));
        result += ']';
    }
    if (fields.raised_health) result += std::format(" raised_health={}", fields.raised_health);
    if (e.undead_family() && e.undead().has_extra_flags()) {
        const auto& body = e.undead();
        result += std::format(" silent={} glowing={} invulnerable={}", body.silent, body.glowing, body.invulnerable);
    }
    if (const auto& s = fields.skeleton) {
        const auto& a = s->activity;
        result += std::format(" skeleton={} rotation=({},{},{}) health={} hurt={} death={} credit={} restored_hurt={}"
                              " no_ai={} no_gravity={} persistent={} left_handed={} pickup={} aggressive={} sheared={}"
                              " in_snow={} converting={} target={}:{} protected={} idle={} attack={} unseen={} search={}"
                              " step={} fire={} drawing={} shot_delay={} sight_ticks={}",
                              static_cast<int>(fields.skeleton_type), s->yaw, s->pitch, s->head_yaw, s->health,
                              s->hurt_time, s->death_time, s->player_credit, s->restored_hurt, s->no_ai,
                              s->no_gravity, s->persistent, s->left_handed, s->can_pick_up_loot, s->aggressive,
                              s->sheared, s->in_snow_time, s->conversion_time, a.target.hi, a.target.lo, a.last_hit,
                              a.idle_ticks, a.attack_delay, a.unseen, a.search_delay, a.waypoint, a.arrow_fire,
                              s->draw, s->shot_delay, s->sight_ticks);
    }
    if (const auto& z = fields.zombie) {
        const auto& a = z->activity;
        result += std::format(" {} rotation=({},{},{}) health={} hurt={} death={} credit={} restored_hurt={}"
                              " baby={} no_ai={} no_gravity={} persistent={} left_handed={} pickup={} break_doors={}"
                              " aggressive={} in_water={} converting={} target={}:{} protected={} idle={} attack={}"
                              " unseen={} search={} step={} fire={}",
                              fields.infected ? "zombie_villager" : fields.piglin ? "zombified_piglin" : fields.drowned ? "drowned" : fields.husk ? "husk" : "zombie",
                              z->yaw, z->pitch, z->head_yaw, z->health, z->hurt_time, z->death_time, z->player_credit,
                              z->restored_hurt, z->baby, z->no_ai, z->no_gravity, z->persistent, z->left_handed,
                              z->can_pick_up_loot, z->can_break_doors, z->aggressive, z->in_water_time, z->conversion_time,
                              a.target.hi, a.target.lo, a.last_hit, a.idle_ticks, a.attack_delay, a.unseen,
                              a.search_delay, a.waypoint, a.arrow_fire);
        if (const auto& p = fields.piglin)
            result += std::format(" anger={} angry_at={}:{} pending={} sound={} alert={} angry_speed={}",
                                  p->anger_time, p->angry_at.hi, p->angry_at.lo, p->pending, p->sound_delay, p->alert_delay,
                                  p->angry_speed);
        if (z->throw_delay || z->sight_ticks)
            result += std::format(" throw_delay={} sight_ticks={}", z->throw_delay, z->sight_ticks);
        if (z->loadout.present()) {
            const auto& p = z->loadout.get();
            for (std::size_t i = 0; i < p.equipment.size(); ++i) {
                const auto& item = p.equipment[i];
                if (item.item || p.drop_chances[i])
                    result += std::format(" gear[{}]={}x{}/{}:{} chance={}", i, item.item, item.count,
                                          item.damage, item.components.hash(), p.drop_chances[i]);
            }
            if (p.follow_bonus) result += std::format(" follow_bonus={}", *p.follow_bonus);
            if (p.knockback_bonus) result += std::format(" knockback_bonus={}", *p.knockback_bonus);
            if (p.reinforcements) result += std::format(" reinforcements={}", *p.reinforcements);
        }
    }
    if (const auto& mite = fields.endermite)
        result += std::format(" endermite lifetime={} rotation=({},{},{}) health={} hurt={} death={}",
                              mite->saved_lifetime(), mite->yaw, mite->pitch, mite->head_yaw,
                              mite->health, mite->hurt_time, mite->death_time);
    if (const auto& m = fields.endermite; m && m->traits.present()) {
        const auto& t = m->traits;
        result += std::format(" no_ai={} no_gravity={} persistent={} left_handed={} restored_hurt={}",
                              t.no_ai, t.no_gravity, t.persistent, t.left_handed, t.restored_hurt);
        if (t.follow_bonus) result += std::format(" follow_bonus={}", *t.follow_bonus);
    }
    if (const auto& m = fields.endermite; m && m->active()) {
        const auto& a = m->activity;
        result += std::format(" target={}:{} protected={} idle={} bite={} unseen={} search={} step={} arrow_fire={}",
                              a.target.hi, a.target.lo, a.last_hit, a.idle_ticks, a.attack_delay, a.unseen, a.search_delay, a.waypoint, a.arrow_fire);
    }
    if (const auto& pearl = fields.player_pearl)
        result += std::format(" pearl={}:{} rotation=({},{}) left_owner={} item={} components={} ticket_delay={}",
                              pearl->owner.hi, pearl->owner.lo, pearl->yaw, pearl->pitch, pearl->left_owner,
                              pearl->projectile.item, pearl->projectile.components.hash(), fields.pearl_ticket_delay);
    if (fields.throwable_mob != entity::Uuid{})
        result += std::format(" caster={}", fields.throwable_mob.text());
    if (const auto& potion = fields.player_splash)
        result += std::format(" splash={}:{} rotation=({},{}) left_owner={} item={} components={}",
                              potion->owner.hi, potion->owner.lo, potion->yaw, potion->pitch, potion->left_owner,
                              potion->projectile.item, potion->projectile.components.hash());
    if (const auto& bottle = fields.player_bottle)
        result += std::format(" bottle={}:{} rotation=({},{}) left_owner={} item={} components={}",
                              bottle->owner.hi, bottle->owner.lo, bottle->yaw, bottle->pitch, bottle->left_owner,
                              bottle->projectile.item, bottle->projectile.components.hash());
    if (const auto& egg = fields.player_egg)
        result += std::format(" egg={}:{} rotation=({},{}) left_owner={} item={} components={}",
                              egg->owner.hi, egg->owner.lo, egg->yaw, egg->pitch, egg->left_owner,
                              egg->projectile.item, egg->projectile.components.hash());
    if (const auto& ball = fields.player_snowball)
        result += std::format(" throw={}:{} rotation=({},{}) left_owner={}",
                              ball->owner.hi, ball->owner.lo, ball->yaw, ball->pitch, ball->left_owner);
    for (const auto* shot : {&fields.player_snowball, &fields.player_egg, &fields.player_bottle,
                             &fields.player_pearl, &fields.player_splash})
        if (*shot && (*shot)->ownerless)
            result += std::format(" ownerless launched={} extinguished={}", (*shot)->launched, (*shot)->extinguished);
    if (fields.player_snowball && !fields.player_snowball->projectile.empty())
        result += std::format(" snowball_components={}", fields.player_snowball->projectile.components.hash());
    if (const auto& shot = fields.player_arrow)
        result += std::format(" bow={}:{} creative_only={} critical={} shake={} rotation=({},{}) left_owner={} power={} punch={}",
                              shot->player_owner().hi, shot->player_owner().lo, shot->creative_only, shot->critical, shot->shake,
                              shot->yaw, shot->pitch,
                              shot->left_owner, shot->power, shot->punch);
    if (const auto& shot = fields.player_arrow; shot && shot->has_origin)
        result += std::format(" launched={} last_impact={} weapon_count={} extinguished={}", shot->launched,
                              shot->last_impact.raw(), shot->weapon.count, shot->extinguished);
    if (fields.spectral_duration != 200)
        result += std::format(" spectral_duration={}", fields.spectral_duration);
    if (!fields.arrow_data.empty()) result += std::format(" arrow_data={}", fields.arrow_data.hash());
    if (const auto& shot = fields.player_arrow; shot && shot->copies_data) result += " copied_data";
    if (const auto& shot = fields.player_arrow; shot && shot->mob)
        result += std::format(" mob_owner={}:{} base_damage={}", shot->mob_owner().high, shot->mob_owner().low,
                              fields.arrow_damage);
    if (const auto& shot = fields.player_arrow; shot && shot->ownerless)
        result += std::format(" ownerless pickup_disabled={} recorded_air={} base_damage={}",
                              shot->pickup_disabled, shot->recorded_air, fields.arrow_damage);
    if (const auto& shot = fields.player_arrow; shot && shot->weapon.item == items::bow)
        result += std::format(" bow={} components={}", shot->weapon.damage, shot->weapon.components.hash());
    if (const auto& shot = fields.player_arrow; shot && shot->weapon.item == items::crossbow) {
        result += std::format(" crossbow={} components={} pierce={}", shot->weapon.damage, shot->weapon.components.hash(), shot->pierce);
        for (const auto id : shot->pierced) result += std::format(" pierced={}", id.value);
        for (const auto key : shot->pierced_players) result += std::format(" pierced_player={}:{}", key.hi, key.lo);
    }
    if (fields.player_arrow && !fields.player_arrow->projectile.empty()) {
        const auto& ammo = fields.player_arrow->projectile;
        result += std::format(" ammunition={} components={}", contracts::pack_stack(ammo), ammo.components.hash());
    }
    if (fields.command_summon) result += " command_summon";
    if (fields.item_owner)
        result += std::format(" item_owner={:016x}{:016x}", fields.item_owner->hi, fields.item_owner->lo);
    if (fields.item_thrower) result += " item_thrower=" + fields.item_thrower->text();
    if (fields.item_no_gravity) result += " item_no_gravity";
    if (fields.item_portal.returning) result += " portal_return";
    if (fields.item_portal.nether_entry) result += " nether_entry=" + pos_text(*fields.item_portal.nether_entry);
    if (fields.item_portal.active())
        result += std::format(" portal_pending={} portal_cooldown={}", fields.item_portal.pending, fields.item_portal.cooldown);
    if (fields.animal) {
        const auto& t = fields.animal->timers;
        result += std::format(" animal_age={} in_love={} egg_lay_time={} no_ai={} no_gravity={}", t.age, t.in_love,
                              t.egg_lay_time ? std::to_string(*t.egg_lay_time) : "none", t.no_ai, bool{fields.animal->no_gravity});
        if (const auto& a = fields.animal->activity; a != animal::BreedActivity{})
            result += std::format(" origin={} decision={} target={}.{} elapsed={}", static_cast<unsigned>(a.origin),
                                  static_cast<unsigned>(a.next), a.target.high, a.target.low, a.elapsed);
        if (const auto& a = fields.animal->activity; a.walking() || fields.animal->hatched)
            result += std::format(" yaw_bits={} waypoint_code={}", a.yaw_bits(), a.waypoint_code);
        if (const auto exact = fields.animal_fractions; exact.present())
            result += std::format(" fractional_health={} previous={}", exact.remaining, exact.previous);
        if (fields.animal->chicken_data(e.kind))
            result += std::format(" chicken_variant={} hatched={}", static_cast<unsigned>(fields.animal->variant),
                                  fields.animal->hatched);
        if (fields.animal->farm_variant(e.kind))
            result += std::format(" farm_variant={}", static_cast<unsigned>(fields.animal->variant));
        if (const auto& traits = fields.animal_traits; traits.present()) {
            result += std::format(" mobile_import={} persistent={} left_handed={}", traits.mobile,
                                  traits.persistent, traits.left_handed);
            if (traits.follow_bonus) result += std::format(" follow_bonus={}", *traits.follow_bonus);
            if (traits.angles()) result += std::format(" rotation={},{}", traits.yaw, traits.pitch);
            if (traits.held_motion) result += " held_motion";
            if (traits.floating) result += " floating";
        }
        if (fields.animal->restored_hurt) result += std::format(" restored_hurt={}", fields.animal->restored_hurt);
        if (const auto impact = fields.animal->snow_contact) result += std::format(" snow_contact={}", *impact);
        if (const auto color = fields.animal->wool_color) result += std::format(" wool_color={}", color);
        if (fields.animal->sheared) result += " sheared";
        if (const auto& r = fields.animal->pig.read(); r.active()) {
            result += std::format(" saddle={} rider={},{} boost={}/{} chance={} silent={}", contracts::pack_stack(r.saddle),
                                  r.rider.hi, r.rider.lo, r.remaining, r.boost, r.drop, r.silent);
        }
        if (fields.animal->timers.grazing) result += std::format(" grazing={}", fields.animal->timers.grazing);
        if (const auto& l = fields.animal->leisure; l.present())
            result += std::format(" leisure={} goal={} {} {} step={}:{} {} {} company={} left={} panic={}", std::to_underlying(l.way), l.goal.x, l.goal.y, l.goal.z,
                                  l.under_way, l.step.x, l.step.y, l.step.z, l.company, l.left, l.panic);
        if (const auto f = fields.animal->food_follow; f.present())
            result += std::format(" food_follow={} cooldown={} route={}", f.active, f.cooldown, f.waypoint);
        if (fields.animal->forced_age) result += std::format(" forced_age={}", fields.animal->forced_age);
        if (const auto& cause = fields.animal->love_cause)
            result += std::format(" love_cause={:016x}{:016x}", cause->hi, cause->lo);
    }
    return result;
}
std::string text(const LevelDump::PendingTick& t) {
    auto result = std::format("tick list={} {} block={} due={} priority={} suborder={}", static_cast<int>(t.list),
                              pos_text(t.tick.pos), static_cast<int>(t.tick.block), t.tick.due, t.tick.priority, t.tick.suborder);
    if (t.tick.registry_target) result += std::format(" target={}", t.tick.registry_target);
    return result;
}
std::string text(const BlockEvent& e) {
    return std::format("block_event {} block={} event={} param={}", pos_text(e.pos), static_cast<int>(e.block), e.event, e.param);
}
std::string text(const std::pair<BlockPos, Tick>& t) { return std::format("turn_off {} at={}", pos_text(t.first), t.second); }
std::string text(const Ticket& t) {
    return std::format("ticket {} {} type={} center={} radius={} level={} expires={}", t.id, contracts::dimension_name(t.dimension),
                       static_cast<int>(t.type), chunk_text(t.center), t.radius, t.level, t.expires);
}
std::string text(const Presence& p) {
    return std::format("presence {:016x}{:016x} at ({},{},{}) spectator={} arrival={}", p.player.hi, p.player.lo, p.position.x, p.position.y,
                       p.position.z, p.spectator, p.arrival);
}
std::string text(const PlayerInventory& p) {
    std::string slots;
    if (p.avatar) {
        const auto& a = *p.avatar;
        slots = std::format("avatar ({},{},{}) mode={} health={} food={} ticks={} ",
                            a.position.x, a.position.y, a.position.z, a.game_mode, a.living.health, a.food, a.living.ticks_alive);
        if (a.vehicle.value) slots += std::format("vehicle={} ", a.vehicle.value);
        if (a.loading) slots += std::format("loading={} ", a.loading);
        if (a.stride.active())
            slots += std::format("stride={}/{} wet={} ", a.stride.distance, a.stride.next, a.stride.wet);
        if (a.has_motion_data()) {
            if (a.glide) {
                const auto m = a.glide->motion;
                slots += std::format("glide=({},{},{}) wear={} ", m.x, m.y, m.z, a.glide->wear_ticks);
            }
            const auto v = a.recent_motion;
            if (a.vertical_motion != 0) slots += std::format("vertical={} ", a.vertical_motion);
            if (const auto m = a.spin_motion; m != contracts::Vec3{})
                slots += std::format("boost=({},{},{}) ", m.x, m.y, m.z);
            slots += std::format("step=({},{},{}) spin={} slot={} weapon={:016x}/{:016x} ", v.x, v.y, v.z, a.spin_ticks, a.spin_slot,
                                 contracts::pack_stack(a.spin_weapon), a.spin_weapon.components.hash());
        }
    }
    for (const auto& e : p.shoulders) slots += "Shoulder " + text(e);
    for (const auto& e : p.saved_boat) slots += "RootVehicle " + text(e);
    for (const auto& pearl : p.pearls)
        slots += std::format("pearl={:016x}{:016x} in {} at ({},{},{}) ", pearl.uuid.high, pearl.uuid.low,
                             static_cast<unsigned>(pearl.dimension), pearl.position.x, pearl.position.y, pearl.position.z);
    if (const auto& m = p.merchant.read(); m.open()) {
        slots += std::format("merchant[{},{},{},{}] ", m.target.value, m.offer, m.standing, m.hero);
        for (const auto& stack : m.payment)
            slots += std::format("payment={:016x}/{:016x} ", contracts::pack_stack(stack), stack.components.hash());
    }
    if (!p.statistics.empty()) {
        for (unsigned i = 0; i < contracts::Statistics::groups; ++i)
            for (const auto& [name, count] : p.statistics.group(static_cast<contracts::StatisticKind>(i)))
                slots += std::format("stat[{},{}]={} ", i, name, count);
    }
    if (const auto& s = p.profile; !s.empty()) {
        slots += std::format("profile score={} warden=({},{},{}) flying={} ", s.score,
                             s.warning_ticks, s.warning_cooldown, s.warning_level, s.flying);
        if (const auto& c = s.contact; !c.empty())
            slots += std::format("credit=({},{},{}) attacker=({},{},{}) ",
                                 c.player.hi, c.player.lo, c.credit, c.attacker.high, c.attacker.low, c.elapsed);
        if (const auto& v = s.entered_nether) slots += std::format("nether=({},{},{}) ", v->x, v->y, v->z);
        if (const auto* a = s.arrival())
            slots += std::format("entry=({},{},{}) damage=({},{},{}) ", a->velocity.x, a->velocity.y, a->velocity.z,
                                 a->hurt_by, a->hurt_time, a->death_time);
    }
    for (std::size_t i = 0; i < p.slots.size(); ++i)
        if (!p.slots[i].empty()) slots += std::format("{}:{}x{}/{} ", i, p.slots[i].item, p.slots[i].count, p.slots[i].damage);
    for (std::size_t i = 0; i < p.table.size(); ++i)
        if (!p.table[i].empty()) slots += std::format("table{}:{}x{}/{} ", i, p.table[i].item, p.table[i].count, p.table[i].damage);
    if (p.table_recipe >= 0) slots += std::format("placed:{} ", p.table_recipe);
    for (std::size_t i = 0; i < p.cutter.size(); ++i)
        if (!p.cutter[i].empty()) slots += std::format("cutter{}:{}x{}/{} ", i, p.cutter[i].item, p.cutter[i].count, p.cutter[i].damage);
    if (p.cutter_recipe >= 0) slots += std::format("recipe:{} ", p.cutter_recipe);
    for (std::size_t i = 0; i < p.smith.size(); ++i)
        if (!p.smith[i].empty()) slots += std::format("smith{}:{}x{}/{} ", i, p.smith[i].item, p.smith[i].count, p.smith[i].damage);
    for (std::size_t i = 0; i < p.grind.size(); ++i)
        if (!p.grind[i].empty()) slots += std::format("grind{}:{}x{}/{} ", i, p.grind[i].item, p.grind[i].count, p.grind[i].damage);
    for (std::size_t i = 0; i < p.loom.size(); ++i)
        if (!p.loom[i].empty()) slots += std::format("loom{}:{}x{}/{} ", i, p.loom[i].item, p.loom[i].count, p.loom[i].damage);
    if (p.loom_pattern >= 0) slots += std::format("pattern:{} ", p.loom_pattern);
    for (std::size_t i = 0; i < p.anvil.size(); ++i)
        if (!p.anvil[i].empty()) slots += std::format("anvil{}:{}x{}/{} ", i, p.anvil[i].item, p.anvil[i].count, p.anvil[i].damage);
    if (!p.anvil_name.empty() || p.anvil_cost != 0) slots += std::format("name:\"{}\" cost:{} ", p.anvil_name, p.anvil_cost);
    for (std::size_t i = 0; i < p.enchant.size(); ++i)
        if (!p.enchant[i].empty()) slots += std::format("enchant{}:{}x{}/{} ", i, p.enchant[i].item, p.enchant[i].count, p.enchant[i].damage);
    for (std::size_t i = 0; i < 3; ++i)
        if (p.enchant_costs[i] != 0 || p.enchant_clues[i] != -1 || p.enchant_clue_levels[i] != -1)
            slots += std::format("offer{}:{}/{}/{} ", i, p.enchant_costs[i], p.enchant_clues[i], p.enchant_clue_levels[i]);
    if (p.xp_seed != 0) slots += std::format("seed:{} ", p.xp_seed);
    if (p.viewing) slots += std::format("viewing:{},{},{} ", p.viewing->x, p.viewing->y, p.viewing->z);
    for (std::size_t i = 0; i < p.ender.size(); ++i)
        if (!p.ender[i].empty()) slots += std::format("ender{}:{}x{}/{} ", i, p.ender[i].item, p.ender[i].count, p.ender[i].damage);
    for (std::size_t i = 0; i < p.extra_equipment.size(); ++i) {
        const auto& piece = p.extra_equipment[i];
        if (!piece.empty()) slots += std::format("{}:{}/{} ", i ? "saddle" : "body", piece.item, piece.damage);
    }
    for (std::size_t i = 0; i < p.beacon.size(); ++i)
        if (!p.beacon[i].empty()) slots += std::format("beacon{}:{}x{}/{} ", i, p.beacon[i].item, p.beacon[i].count, p.beacon[i].damage);
    return std::format("player {:016x}{:016x} cursor={}x{} slots=[{}] xp={}+{}/{} xp_ready={}", p.player.hi, p.player.lo, p.cursor.item,
                       p.cursor.count, slots, p.xp_level, p.xp_progress, p.xp_total, p.xp_ready);
}

template <class T>
std::string compare(std::string_view name, const std::vector<T>& a, const std::vector<T>& b) {
    const auto n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i)
        if (!(a[i] == b[i])) return std::format("{}[{}]: {} != {}", name, i, text(a[i]), text(b[i]));
    if (a.size() != b.size())
        return std::format("{}: size {} != {}; next: {}", name, a.size(), b.size(),
                           a.size() > n ? text(a[n]) : text(b[n]));
    return {};
}
} // namespace

SavedPearl SavedPearl::save(const Entity& e, contracts::DimensionId level) {
    const auto& shot = e.ender_pearl().thrown.value();
    return {level, e.uuid, e.position, e.velocity, e.own_random, shot.yaw, shot.pitch, shot.left_owner, shot.projectile};
}

Entity SavedPearl::resume(contracts::PlayerKey owner, EntityId id) const {
    Entity e{EntityKind::ender_pearl};
    e.id = id;
    e.uuid = uuid;
    e.position = position;
    e.velocity = velocity;
    e.seeded = true;
    e.own_random = own_random;
    e.ender_pearl().thrown = SnowballThrow{owner, yaw, pitch, left_owner, projectile};
    return e;
}

bool WorldDump::has_saved_pearls() const {
    return std::ranges::any_of(players, [](const auto& p) { return !p.pearls.empty(); });
}

bool PlayerInventory::valid_shoulders() const noexcept {
    if (shoulder_mask > 3 || shoulders.size() != static_cast<std::size_t>(std::popcount(shoulder_mask)) ||
        shoulder_delay > 20) return false;
    if (shoulders.empty()) return !shoulder_delay && !shoulder_release;
    if (!avatar || player == contracts::PlayerKey{} ||
        (shoulders.size() == 2 && shoulders.front().uuid == shoulders.back().uuid)) return false;
    for (std::size_t i = 0; i < shoulders.size(); ++i) {
        const auto& e = shoulders[i];
        if (e.id.value != i + 1 || e.kind != EntityKind::parrot || !e.matches_kind() ||
            e.uuid == entity::Uuid{} || e.uuid == entity::Uuid{player.hi, player.lo} || e.returns ||
            !contracts::within_border(e.position) || !valid_velocity(e.velocity) || e.leash() ||
            e.own_random >> 48 || (!e.seeded && e.own_random) || entity_payload_fault(e) ||
            e.mob().health <= 0 || e.mob().victim != entity::Uuid{} ||
            e.mob().equipped().mate.value || e.mob().equipped().courtship) return false;
    }
    return true;
}

bool PlayerInventory::valid_profile() const noexcept {
    if (profile.empty()) return true;
    if (!profile.contact.valid()) return false;
    if (!profile.command_name.empty() && !contracts::BindPlayerName::legal(profile.command_name)) return false;
    if (player == contracts::PlayerKey{} || !avatar || (profile.flying && avatar->game_mode != 1) ||
        profile.warning_ticks < 0 || profile.warning_cooldown < 0 ||
        profile.warning_level < 0 || profile.warning_level > 4) return false;
    if (const auto& entry = profile.entered_nether) {
        if (avatar->dimension != contracts::DimensionId::the_nether || !contracts::within_border(*entry) ||
            entry->y < -4096. || entry->y > 4096.) return false;
    }
    if (const auto* cold = profile.arrival()) {
        const auto v = cold->velocity;
        if (!contracts::finite(v) || std::abs(v.x) > 10. || std::abs(v.y) > 10. || std::abs(v.z) > 10. ||
            (avatar->glide && v != contracts::Vec3{}) || cold->hurt_time > 10 ||
            (!avatar->living.dead && cold->death_time)) return false;
    }
    return true;
}

bool PlayerInventory::valid_merchant(const contracts::VersionBundle& bundle) const noexcept {
    const auto& session = merchant.read();
    if (!session.open()) return session == MerchantSession{};
    if (!avatar || player == contracts::PlayerKey{} || session.target.value == UINT64_MAX ||
        session.offer >= contracts::max_merchant_offers || session.hero > 256 || bundle.rules->id != contracts::portal_rules) return false;
    for (const auto& stack : session.payment) {
        if (stack == ItemStack{}) continue;
        if (!items::valid(stack.item) || !stack.count || stack.count > items::most_held(stack) ||
            !items::valid_damage(stack) || (!stack.components.empty() && stack.components.protocol() != bundle.protocol))
            return false;
    }
    return true;
}

bool PlayerInventory::valid_extra_equipment(const contracts::VersionBundle& bundle) const noexcept {
    for (const auto& stack : extra_equipment) {
        if (stack == ItemStack{}) continue;
        if (!avatar || bundle.protocol != 772 || bundle.rules->id != contracts::portal_rules ||
            !items::valid(stack.item) || !stack.count || stack.count > items::most_held(stack) ||
            !items::valid_damage(stack) || (!stack.components.empty() && stack.components.protocol() != 772)) return false;
    }
    return true;
}

bool PigRide::valid() const noexcept {
    if (remaining > boost || (boost && (boost < 140 || boost > 980)) || !(drop >= 0.f && drop <= 2.f)) return false;
    if (saddle.empty()) return saddle == contracts::ItemStack{} && rider == contracts::PlayerKey{};
    return saddle.item == items::saddle && saddle.count == 1 && !saddle.damage;
}

bool WorldDump::valid_saved_pearls(const contracts::VersionBundle& bundle) const {
    std::set<contracts::PlayerKey> absent;
    for (const auto& p : players) {
        if (!p.valid_shoulders()) return false;
        if (!p.shoulders.empty()) {
            if (!entity_namespace || bundle.rules->id != contracts::portal_rules) return false;
            for (const auto& e : p.shoulders)
                if (e.last_tick > time || e.piston_tick > time) return false;
        }
        if (p.pearls.empty() && p.saved_boat.empty()) continue;
        if (!p.saved_boat.empty()) {
            if (bundle.rules->id != contracts::portal_rules || !detail::boats::valid_parked(p)) return false;
            for (const auto& e : p.saved_boat)
                if (e.last_tick > time || e.piston_tick > time) return false;
        }
        if (!entity_namespace || !p.avatar || p.player == contracts::PlayerKey{} || !absent.insert(p.player).second ||
            p.pearls.size() > INT32_MAX) return false;
        for (const auto& pearl : p.pearls) {
            if (!contracts::valid_dimension(static_cast<std::uint8_t>(pearl.dimension)) || pearl.uuid == entity::Uuid{} ||
                !contracts::within_border(pearl.position) || !valid_velocity(pearl.velocity) || pearl.own_random >> 48)
                return false;
            const auto& shape = bundle.shape(pearl.dimension);
            if (pearl.position.y < shape.min_y - 131072.0 ||
                pearl.position.y >= shape.min_y + shape.height + 4096.0) return false;
            const auto e = pearl.resume(p.player, {1});
            if (!e.supports_pearl(bundle) || entity_payload_fault(e)) return false;
        }
    }
    if (absent.empty()) return true;
    for (const auto& l : levels) {
        for (const auto& p : l.presences)
            if (absent.contains(p.player)) return false;
        for (const auto& e : l.entities)
            if (e.kind == EntityKind::ender_pearl && e.matches_kind() && e.ender_pearl().thrown &&
                absent.contains(e.ender_pearl().thrown->owner)) return false;
    }
    // IdentityIndex checks UUIDs against other players and live or saved
    // entities, including pearls belonging to another disconnected owner.
    return true;
}

bool WorldDump::has_entity_identity() const {
    if (entity_namespace || has_saved_pearls()) return true;
    for (const auto& level : levels)
        for (const auto& e : level.entities)
            if (e.uuid != entity::Uuid{}) return true;
    return false;
}

bool Raid::valid() const {
    if (id <= 0 || !contracts::within_border(center) || center.y < -4096 || center.y > 4096 ||
        (spawn && (!contracts::within_border(*spawn) || spawn->y < -4096 || spawn->y > 4096)) ||
        ticks < 0 || cooldown > 300 || post > 40 || celebration > 600 ||
        omen > 5 || (waves != 3 && waves != 5 && waves != 7) || groups > limit() ||
        status > RaidStatus::stopped || !std::isfinite(total) || total < 0.f ||
        heroes.size() > 65535 || members.size() > 65535) return false;
    std::set<contracts::PlayerKey> unique;
    for (auto key : heroes)
        if (key == contracts::PlayerKey{} || !unique.insert(key).second) return false;
    unique.clear();
    for (const auto& m : members) {
        if (m.uuid == contracts::PlayerKey{} || !unique.insert(m.uuid).second || !m.wave || m.wave > groups ||
            !std::isfinite(m.health) || m.health < 0.f) return false;
    }
    return true;
}

bool RaidState::valid() const {
    if (marks.size() > 65535) return false;
    std::set<contracts::PlayerKey> marked;
    for (const auto& m : marks)
        if (m.player == contracts::PlayerKey{} || !marked.insert(m.player).second ||
            (m.dimension != contracts::DimensionId::overworld && m.dimension != contracts::DimensionId::the_end) ||
            !contracts::within_border(m.origin) || m.origin.y < -4096 || m.origin.y > 4096) return false;
    for (const auto& l : levels) {
        if (l.last_id < 0 || l.events.size() > 65535) return false;
        std::set<std::int32_t> ids;
        std::set<contracts::PlayerKey> actors;
        for (const auto& r : l.events) {
            if (!r.valid() || r.id > l.last_id || !ids.insert(r.id).second) return false;
            for (const auto& m : r.members)
                if (!actors.insert(m.uuid).second) return false;
        }
    }
    return true;
}

std::string first_difference(const WorldDump& a, const WorldDump& b) {
    if (a.time != b.time) return std::format("time {} != {}", a.time, b.time);
    if (a.next_entity_id != b.next_entity_id) return std::format("next_entity_id {} != {}", a.next_entity_id, b.next_entity_id);
    if (a.entity_namespace != b.entity_namespace) {
        const auto ns = [](const auto& id) { return id ? std::format("{:016x}{:016x}", id->high, id->low) : "unset"; };
        return std::format("entity_namespace {} != {}", ns(a.entity_namespace), ns(b.entity_namespace));
    }
    if (a.started != b.started) return std::format("started {} != {}", a.started, b.started);
    if (a.scores != b.scores) return "global scoreboard";
    if (a.bossbars != b.bossbars) return "global boss bars";
    if (a.command_storage != b.command_storage) return "command storage";
    if (!(a.templates == b.templates)) return "structure templates";
    if (a.game_rules != b.game_rules) {
        for (const auto& [name, value] : a.game_rules)
            if (!b.game_rules.contains(name) || b.game_rules.at(name) != value)
                return std::format("game rule {}: {} != {}", name, value, b.game_rules.contains(name) ? std::to_string(b.game_rules.at(name)) : "unset");
        return "game rules: set only in the second";
    }
    if (a.day_time != b.day_time) return std::format("day time {} != {}", a.day_time, b.day_time);
    if (a.darkness != b.darkness) return "darkness of the last tick";
    if (a.spawn_monsters != b.spawn_monsters) return "monster spawning";
    if (a.traders != b.traders) return "wandering trader schedule";
    if (a.schedule != b.schedule) return "scheduled functions";
    if (a.insomnia_delay != b.insomnia_delay) return "insomnia countdown";
    if (a.siege != b.siege) return "zombie siege";
    if (a.patrol_delay != b.patrol_delay) return "patrol countdown";
    if (a.raids != b.raids) return "raids";
    if (a.spawn_water_ambient != b.spawn_water_ambient) return "water ambient spawning";
    if (a.default_game_mode != b.default_game_mode) return "default game mode";
    if (a.end_fight != b.end_fight) return "End fight";
    if (a.world_spawn != b.world_spawn) return "overworld spawn";
    if (a.border != b.border) return "world border";
    if (a.command_blocks != b.command_blocks || a.forced_modes != b.forced_modes) return "command block setting";
    if (a.host_rules != b.host_rules) return "server rules";
    if (a.difficulty != b.difficulty) return std::format("difficulty {} != {}", a.difficulty, b.difficulty);
    if (a.difficulty_locked != b.difficulty_locked) return "difficulty lock";
    if (a.sequence_settings != b.sequence_settings) return "random sequence settings";
    if (a.weather != b.weather) {
        const auto text = [](const Weather& w) {
            return std::format("clear {} rain {}{} thunder {}{} levels {} {}", w.clear_time, w.raining ? "on " : "off ", w.rain_time,
                               w.thundering ? "on " : "off ", w.thunder_time, w.rain_level, w.thunder_level);
        };
        return std::format("weather {} != {}", text(a.weather), text(b.weather));
    }
    if (a.levels.size() != b.levels.size()) return std::format("levels: {} != {}", a.levels.size(), b.levels.size());
    for (std::size_t i = 0; i < a.levels.size(); ++i) {
        const auto& la = a.levels[i];
        const auto& lb = b.levels[i];
        const auto name = contracts::dimension_name(la.dimension);
        if (la.dimension != lb.dimension)
            return std::format("level {}: {} != {}", i, name, contracts::dimension_name(lb.dimension));
        if (la.next_suborder != lb.next_suborder)
            return std::format("{} next_suborder {} != {}", name, la.next_suborder, lb.next_suborder);
        if (la.next_block_entity_order != lb.next_block_entity_order)
            return std::format("{} next_block_entity_order {} != {}", name, la.next_block_entity_order, lb.next_block_entity_order);
        if (la.last_active != lb.last_active) return std::format("{} last_active {} != {}", name, la.last_active, lb.last_active);
        if (la.random != lb.random) return std::format("{} level random {:#x} != {:#x}", name, la.random, lb.random);
        if (la.random_tick != lb.random_tick) return std::format("{} random tick state {:#x} != {:#x}", name, la.random_tick, lb.random_tick);
        if (la.pending_structures != lb.pending_structures)
            return std::format("{} unfinished structures differ ({} vs {} columns)",
                               name, la.pending_structures.size(), lb.pending_structures.size());
        if (la.sequences != lb.sequences) return std::format("{} random sequences ({} != {})", name, la.sequences.size(), lb.sequences.size());
        // The overworld's differences keep their short form.
        const auto prefix = la.dimension == contracts::DimensionId::overworld ? std::string{} : std::string(name) + " ";
        for (auto s : {compare("chunks", la.chunks, lb.chunks), compare("blocks", la.blocks, lb.blocks),
                       compare("block_entities", la.block_entities, lb.block_entities),
                       compare("entities", la.entities, lb.entities), compare("ticks", la.ticks, lb.ticks),
                       compare("block_events", la.block_events, lb.block_events), compare("turn_offs", la.turn_offs, lb.turn_offs),
                       compare("presences", la.presences, lb.presences)})
            if (!s.empty()) return prefix + s;
    }
    for (auto s : {compare("tickets", a.tickets, b.tickets), compare("players", a.players, b.players)})
        if (!s.empty()) return s;
    if (a.last_map_id != b.last_map_id) return std::format("last map id {} != {}", a.last_map_id, b.last_map_id);
    if (a.maps.size() != b.maps.size()) return std::format("maps: {} != {}", a.maps.size(), b.maps.size());
    for (std::size_t i = 0; i < a.maps.size(); ++i)
        if (a.maps[i] != b.maps[i]) return std::format("map {} (#{} in the second)", a.maps[i].id, b.maps[i].id);
    return {};
}

namespace {
class Hasher {
public:
    void add(std::uint64_t v) {
        h_ ^= v + 0x9E3779B97F4A7C15ULL + (h_ << 6) + (h_ >> 2);
        h_ = (h_ ^ (h_ >> 30)) * 0xBF58476D1CE4E5B9ULL;
        h_ = (h_ ^ (h_ >> 27)) * 0x94D049BB133111EBULL;
        h_ ^= h_ >> 31;
    }
    void add(BlockPos p) { add(static_cast<std::uint32_t>(p.x)); add(static_cast<std::uint32_t>(p.y)); add(static_cast<std::uint32_t>(p.z)); }
    void add(Vec3 v) { add(std::bit_cast<std::uint64_t>(v.x)); add(std::bit_cast<std::uint64_t>(v.y)); add(std::bit_cast<std::uint64_t>(v.z)); }
    [[nodiscard]] std::uint64_t value() const { return h_; }

private:
    std::uint64_t h_{0x243F6A8885A308D3ULL};
};

void add_doors(Hasher& h, const DoorKeeping& m) {
    if (m.empty()) return;
    h.add(0x206u); h.add(m.wait);
    if (m.ahead) h.add(*m.ahead);
    for (const auto& door : m.doors) if (door) h.add(*door);
}

void add_equipment(Hasher& h, const EquipmentState& a, contracts::GroundSpecies type) {
    aim_record(a.aim.read(), type, [&]<class T>(const T& field) {
        if constexpr (std::same_as<T, contracts::PlayerKey>) { h.add(field.hi); h.add(field.lo); }
        else if constexpr (std::same_as<T, float>) h.add(std::bit_cast<std::uint32_t>(field));
        else h.add(field);
        return true;
    });
    const auto& e = a.profile;
    const auto stack = [&](const ItemStack& item) {
        h.add(contracts::pack_stack(item));
        h.add(item.components.hash());
    };
    const auto site = [&](const std::optional<contracts::VillageSite>& s) {
        h.add(s.has_value());
        if (s) { h.add(std::to_underlying(s->dimension)); h.add(s->position); }
    };
    for (const auto& item : e.gear) stack(item);
    for (auto x : e.drop) h.add(std::bit_cast<std::uint32_t>(x));
    h.add(e.inventory.size());
    for (const auto& item : e.inventory) stack(item);
    h.add(e.attributes.size());
    for (auto x : e.attributes) h.add(std::to_underlying(x));
    h.add(e.love_cause.hi); h.add(e.love_cause.lo);
    h.add(e.age); h.add(e.forced_age); h.add(e.love); h.add(e.pickup);
    h.add(e.data.index());
    if (const auto* m = std::get_if<contracts::MountData>(&e.data)) {
        h.add(m->owner.hi); h.add(m->owner.lo);
        h.add(std::bit_cast<std::uint64_t>(m->maximum)); h.add(std::bit_cast<std::uint64_t>(m->speed));
        h.add(std::bit_cast<std::uint64_t>(m->jump)); h.add(m->last_pose);
        if (m->species == contracts::GroundSpecies::skeleton_horse) {
            h.add(m->trap); h.add(m->trap_age); h.add(a.jockey.value);
        }
        if (contracts::llama_species(m->species)) {
            h.add(m->strength);
            h.add(a.spit_delay); h.add(a.spit_target.high); h.add(a.spit_target.low);
        }
        if (m->species == contracts::GroundSpecies::trader_llama) h.add(m->despawn);
        h.add(m->variant); h.add(m->temper); h.add(m->tame); h.add(m->bred); h.add(m->eating);
    } else if (const auto* s = std::get_if<contracts::StandData>(&e.data)) {
        for (const auto& part : s->pose) for (auto x : part) h.add(std::bit_cast<std::uint32_t>(x));
        h.add(s->disabled); h.add(s->small); h.add(s->arms);
        h.add(s->no_base); h.add(s->marker); h.add(s->invisible); h.add(s->legacy_speed);
    } else if (const auto* y = std::get_if<contracts::AllayData>(&e.data)) {
        h.add(y->liked_player.hi); h.add(y->liked_player.lo); site(y->note_block);
        h.add(y->duplication); h.add(y->note_ticks); h.add(y->pickup_delay);
        h.add(y->cage_speed); h.add(y->can_duplicate);
    } else if (const auto* n = std::get_if<contracts::NetherData>(&e.data)) {
        site(n->home); h.add(n->overworld); h.add(n->immune); h.add(n->cannot_hunt); h.add(n->baby);
    }
    if (std::holds_alternative<std::monostate>(e.data)) {
        h.add(a.boost); h.add(a.remaining); h.add(a.shivering);
    }
    if (const auto* r = std::get_if<contracts::RaiderData>(&e.data)) {
        h.add(a.casting); h.add(a.warmup); h.add(a.sight);
        h.add(a.conjure); h.add(a.secondary); h.add(a.primary);
        h.add(a.last_blind.hi); h.add(a.last_blind.lo);
        if (a.casting == 3 && a.warmup) { h.add(a.wool_target.hi); h.add(a.wool_target.lo); }
        if (a.jockey.value) { h.add(0x7269646572ULL); h.add(a.jockey.value); }
        h.add(r->patrol.has_value());
        if (r->patrol) h.add(*r->patrol);
        h.add(r->raid); h.add(r->wave); h.add(r->spell); h.add(r->attack); h.add(r->stun); h.add(r->roar);
        h.add(r->can_join); h.add(r->leader); h.add(r->patrolling); h.add(r->johnny);
    }
    if (const auto* v = std::get_if<contracts::VexData>(&e.data)) {
        h.add(v->owner.hi); h.add(v->owner.lo);
        h.add(v->bound.has_value());
        if (v->bound) h.add(*v->bound);
        h.add(v->life.has_value());
        if (v->life) h.add(*v->life);
    }
    if (const auto* w = std::get_if<contracts::WitherData>(&e.data)) h.add(w->invulnerable);
    if (const auto* g = std::get_if<contracts::SnowGolemData>(&e.data)) h.add(g->pumpkin);
    if (const auto* s = std::get_if<contracts::ShulkerData>(&e.data)) {
        h.add(s->face); h.add(s->peek); h.add(s->color); h.add(s->covered);
    }
    if (const auto* home = std::get_if<contracts::ElderHome>(&e.data)) {
        h.add(home->radius);
        if (home->center) h.add(*home->center);
    }
    if (const auto* c = std::get_if<contracts::CreakingData>(&e.data)) {
        h.add(c->home.has_value()); if (c->home) h.add(*c->home);
        h.add(c->recoil); h.add(c->crumbling); h.add(c->probe); h.add(c->trapped); h.add(c->active); h.add(c->frozen);
    }
    if (const auto* f = std::get_if<contracts::PhantomData>(&e.data)) {
        h.add(f->size); h.add(f->anchor.has_value()); if (f->anchor) h.add(*f->anchor);
    }
    if (const auto* w = std::get_if<contracts::wildlife::Data>(&e.data)) {
        contracts::wildlife::record(*w, [&](const auto& value) {
            if constexpr (std::same_as<std::remove_cvref_t<decltype(value)>, contracts::PlayerKey>) {
                h.add(value.hi);
                h.add(value.lo);
            } else h.add(value);
            return true;
        });
    }
    if (const auto* ghast = std::get_if<contracts::HappyGhastData>(&e.data)) {
        h.add(ghast->home); h.add(ghast->radius); h.add(ghast->still);
        h.add(a.flight_delay); h.add(a.descending); h.add(a.standing_player);
        h.add(a.flight_goal.has_value());
        if (a.flight_goal)
            for (double x : {a.flight_goal->x, a.flight_goal->y, a.flight_goal->z}) h.add(std::bit_cast<std::uint64_t>(x));
    }
    for (std::size_t i = 0; i < a.rider_fields(); ++i) {
        h.add(a.riders[i].hi); h.add(a.riders[i].lo);
    }
    h.add(a.mate.value); h.add(a.admire); h.add(a.flee); h.add(a.hunting_delay); h.add(a.celebration);
    h.add(a.restored_hurt); h.add(a.hit_window); h.add(a.courtship); h.add(a.graze);
    h.add(a.rear); h.add(a.mouth); h.add(a.dash); h.add(a.jump); h.add(a.charge);
    h.add(a.cooled); h.add(a.dancing); h.add(a.charging); h.add(a.saddled_jump);
    h.add(a.refuse); h.add(a.shot_delay); h.add(a.repellent_ticks);
    h.add(a.repellent.has_value());
    if (a.repellent) h.add(*a.repellent);
    h.add(a.music.has_value());
    if (a.music) h.add(*a.music);
    h.add(a.note.has_value());
    if (a.note) {
        const auto& note = *a.note;
        const auto p = note.signal.origin;
        for (double x : {p.x, p.y, p.z}) h.add(std::bit_cast<std::uint64_t>(x));
        h.add(note.signal.source.high); h.add(note.signal.source.low);
        h.add(note.tick); h.add(std::bit_cast<std::uint32_t>(note.distance)); h.add(note.delay);
    }
    add_doors(h, a.doors);
}
void add_village(Hasher& h, const VillageState& v) {
    const auto& d = v.profile.data;
    h.add(std::to_underlying(d.type)); h.add(std::to_underlying(d.job)); h.add(d.level);
    const auto number = [&](std::int32_t x) { h.add(static_cast<std::uint32_t>(x)); };
    const auto stack = [&](const ItemStack& item) {
        h.add(contracts::pack_stack(item));
        h.add(item.components.hash());
    };
    number(d.xp);
    h.add(v.profile.offers.size());
    for (const auto& a : v.profile.offers) {
        stack(a.buy); stack(a.second); stack(a.sell);
        number(a.uses); number(a.max_uses); number(a.xp); number(a.demand); number(a.special_price);
        h.add(std::bit_cast<std::uint32_t>(a.price_multiplier)); h.add(a.reward);
    }
    h.add(v.gossips.size());
    for (const auto& g : v.gossips) {
        h.add(g.target.hi); h.add(g.target.lo); h.add(std::to_underlying(g.type)); number(g.value);
    }
    h.add(v.inventory.size());
    for (const auto& item : v.inventory) stack(item);
    for (const auto& site : {v.home, v.work, v.meeting, v.potential_job}) {
        h.add(site.has_value());
        if (site) { h.add(std::to_underlying(site->dimension)); h.add(site->position); }
    }
    for (const auto& stamp : {v.last_work, v.last_slept, v.last_woken}) {
        h.add(stamp.has_value());
        if (stamp) h.add(static_cast<std::uint64_t>(*stamp));
    }
    h.add(static_cast<std::uint64_t>(v.restock)); h.add(static_cast<std::uint64_t>(v.decay));
    number(v.age); number(v.forced_age); number(v.curing); h.add(v.healer.hi); h.add(v.healer.lo);
    h.add(v.golem_delay); h.add(v.panic); h.add(v.breeding); h.add(v.assignment);
    h.add(v.food); h.add(v.restocks); h.add(v.promotion); h.add(v.refusal); h.add(v.restored_hurt);
    h.add(v.can_pick_up); h.add(v.speed_attribute); h.add(v.cooled); h.add(v.sleeping);
    h.add(v.empty_offers); h.add(v.empty_gossips);
    for (auto attribute : v.attributes) h.add(attribute);
    if (v.attack_attribute) h.add(0x100u + v.attack_attribute);
    if (v.mate.value) { h.add(0x200u); h.add(v.mate.value); }
    if (v.stock_day) { h.add(0x201u); h.add(static_cast<std::uint64_t>(*v.stock_day)); }
    if (v.released_work) h.add(0x202u);
    if (v.returning_home) h.add(0x203u);
    if (v.skipped_jobs) { h.add(0x204u); h.add(v.skipped_jobs); }
    if (v.gift_delay) { h.add(0x205u); h.add(v.gift_delay); }
    add_doors(h, v.doors);
}
} // namespace

std::uint64_t digest(const WorldDump& d) {
    Hasher h;
    const auto hash_id = [&](std::string_view id) {
        h.add(id.size());
        for (const char c : id) h.add(static_cast<unsigned char>(c));
    };
    const auto hash_attributes = [&](const contracts::SavedAttributes& saved) {
        h.add(saved.entries().size());
        for (const auto& a : saved.entries()) {
            h.add(std::to_underlying(a.key)); h.add(a.base.has_value());
            if (a.base) h.add(std::bit_cast<std::uint64_t>(*a.base));
            h.add(a.modifiers.size());
            for (const auto& m : a.modifiers) {
                hash_id(m.id);
                h.add(std::bit_cast<std::uint64_t>(m.amount));
                h.add(std::to_underlying(m.operation) | (m.derived ? 4U : 0U));
            }
        }
    };
    // Only tagged subjects contribute, so older worlds keep their hash.
    const auto hash_labels = [&](const EntityTags& tags) {
        if (tags.values().empty()) return;
        h.add(0x434d445f54414753ULL);
        h.add(tags.values().size());
        for (const auto& tag : tags.values()) {
            h.add(tag.size());
            for (const unsigned char c : tag) h.add(static_cast<std::uint32_t>(c));
        }
    };
    const auto hash_locator = [&](const contracts::LocatorSettings& value) {
        if (!value.active()) return;
        h.add(0x4c4f4341544f5231ULL);
        h.add(value.icon.style.size());
        for (unsigned char c : value.icon.style) h.add(c);
        h.add(value.icon.color.has_value());
        if (value.icon.color) h.add(std::bit_cast<std::uint32_t>(*value.icon.color));
        h.add(value.transmit.has_value());
        if (value.transmit) h.add(std::bit_cast<std::uint64_t>(*value.transmit));
        h.add(value.receive.has_value());
        if (value.receive) h.add(std::bit_cast<std::uint64_t>(*value.receive));
    };
    const auto hash_effects = [&](const std::vector<effects::Effect>& list) {
        h.add(list.size());
        for (const auto& effect : list) {
            h.add(effect.id); h.add(effect.levels.size());
            for (const auto& level : effect.levels) {
                h.add(level.amplifier); h.add(level.duration);
                h.add(level.ambient); h.add(level.particles); h.add(level.icon);
            }
        }
    };
    h.add(d.time);
    h.add(d.next_entity_id);
    // Preserve the digest of the legacy rules and all frozen replays.
    if (d.entity_namespace) { h.add(d.entity_namespace->high); h.add(d.entity_namespace->low); }
    h.add(d.started);
    h.add(d.game_rules.size());
    for (const auto& [name, value] : d.game_rules) {
        for (const char ch : name) h.add(static_cast<std::uint64_t>(static_cast<unsigned char>(ch)));
        h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(value)));
    }
    h.add(static_cast<std::uint64_t>(d.day_time));
    h.add(d.difficulty);
    if (d.difficulty_locked) { h.add(UINT64_MAX); h.add(0x4c4f434b); }
    if (d.command_blocks) { h.add(UINT64_MAX); h.add(0x434d444f); }
    if (d.forced_modes) { h.add(UINT64_MAX); h.add(0x464d4f44); }
    if (const auto& r = d.host_rules; r != contracts::HostRules{}) {
        h.add(UINT64_MAX);
        h.add(0x484f5354);
        h.add((r.pvp ? 1U : 0U) | (r.nether ? 2U : 0U) | (r.hardcore ? 4U : 0U));
        h.add(static_cast<std::uint32_t>(r.size));
        h.add(static_cast<std::uint32_t>(r.chain));
    }
    if (d.world_spawn) {
        h.add(UINT64_MAX);
        h.add(0x5350574e);
        h.add(d.world_spawn->position);
        h.add(std::bit_cast<std::uint32_t>(d.world_spawn->angle));
    }
    if (d.spawn_monsters) h.add(0x6d6f6e7374657273ULL);
    if (d.border != contracts::WorldBorder{}) {
        const auto& b = d.border;
        h.add(0x626f72646572ULL);
        for (const double v : {b.x, b.z, b.from, b.to, b.damage, b.buffer}) h.add(std::bit_cast<std::uint64_t>(v));
        for (const auto v : {b.duration, b.elapsed}) h.add(static_cast<std::uint64_t>(v));
        for (const auto v : {b.warning_blocks, b.warning_seconds}) h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(v)));
    }
    if (!d.schedule.empty()) {
        h.add(0x5343484544554c45ULL);
        h.add(d.schedule.entries().size());
        for (const auto& entry : d.schedule.entries()) {
            h.add(static_cast<std::uint64_t>(entry.due)); h.add(entry.tag); h.add(entry.id.size());
            for (const unsigned char c : entry.id) h.add(static_cast<std::uint32_t>(c));
        }
    }
    if (d.traders != TraderSchedule{}) {
        const auto& t = d.traders;
        h.add(0x7472616465727301ULL);
        h.add(t.delay); h.add(t.chance); h.add(t.interval); h.add(t.last.high); h.add(t.last.low);
    }
    if (d.darkness) { h.add(0x6461726b6e657373ULL); h.add(*d.darkness); }
    if (d.insomnia_delay) { h.add(0x696e736f6d6e6961ULL); h.add(d.insomnia_delay); }
    if (const auto& s = d.siege; s != SiegeState{}) {
        h.add(0x7369656765ULL); h.add(s.spot); h.add(s.left); h.add(s.delay); h.add(std::to_underlying(s.stage));
    }
    if (!d.raids.empty()) {
        h.add(0x7261696473ULL);
        const auto key = [&](contracts::PlayerKey k) { h.add(k.hi); h.add(k.lo); };
        h.add(d.raids.marks.size());
        for (const auto& m : d.raids.marks) { key(m.player); h.add(m.origin); h.add(std::to_underlying(m.dimension)); }
        for (const auto& level : d.raids.levels) {
            h.add(level.last_id); h.add(level.clock); h.add(level.events.size());
            for (const auto& r : level.events) {
                h.add(r.id); h.add(r.center); h.add(r.spawn.has_value());
                if (r.spawn) h.add(*r.spawn);
                h.add(r.ticks); h.add(r.cooldown); h.add(r.post); h.add(r.celebration);
                h.add(r.omen); h.add(r.groups); h.add(r.waves); h.add(std::to_underlying(r.status));
                h.add(r.started); h.add(r.active); h.add(std::bit_cast<std::uint32_t>(r.total));
                h.add(r.heroes.size());
                for (auto id : r.heroes) key(id);
                h.add(r.members.size());
                for (const auto& m : r.members) {
                    key(m.uuid);
                    h.add(std::bit_cast<std::uint32_t>(m.health)); h.add(m.wave);
                }
            }
        }
    }
    if (d.patrol_delay) { h.add(0x706174726f6cULL); h.add(d.patrol_delay); }
    if (d.spawn_water_ambient) h.add(0x6171756174696373ULL);
    if (d.end_fight) {
        const auto& fight = *d.end_fight;
        h.add(0x656e646669676874ULL);
        h.add(fight.needs_scan | fight.killed << 1 | fight.previously_killed << 2 | fight.find_crystals << 3 |
              fight.portal.has_value() << 4 | fight.dragon.has_value() << 5);
        if (fight.dragon) { h.add(fight.dragon->high); h.add(fight.dragon->low); }
        if (fight.portal) {
            h.add(static_cast<std::uint32_t>(fight.portal->x));
            h.add(static_cast<std::uint32_t>(fight.portal->y));
            h.add(static_cast<std::uint32_t>(fight.portal->z));
        }
        h.add(fight.gateways.size());
        for (auto index : fight.gateways) h.add(index);
        h.add(fight.audience_clock); h.add(fight.crystal_clock);
        h.add(fight.absent_ticks); h.add(fight.crystals);
        h.add(fight.ritual_tick);
        for (const auto& id : fight.offerings) { h.add(id.high); h.add(id.low); }
    }
    if (d.default_game_mode) {
        h.add(0x67616d656d6f6465ULL);
        h.add(*d.default_game_mode);
    }
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(d.sequence_settings.salt)));
    h.add(static_cast<std::uint64_t>(d.sequence_settings.include_world_seed) | static_cast<std::uint64_t>(d.sequence_settings.include_sequence_id) << 1);
    const auto& w = d.weather;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(w.clear_time)));
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(w.rain_time)));
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(w.thunder_time)));
    h.add(static_cast<std::uint64_t>(w.raining) | static_cast<std::uint64_t>(w.thundering) << 1);
    h.add(std::bit_cast<std::uint32_t>(w.rain_level));
    h.add(std::bit_cast<std::uint32_t>(w.thunder_level));
    h.add(d.levels.size());
    for (const auto& l : d.levels) {
        h.add(static_cast<std::uint64_t>(l.dimension));
        h.add(l.next_suborder);
        h.add(l.next_block_entity_order);
        h.add(l.last_active);
        h.add(l.random);
        h.add(l.random_tick);
        h.add(l.sequences.size());
        for (const auto& [id, sequence] : l.sequences) {
            for (const char ch : id) h.add(static_cast<std::uint64_t>(static_cast<unsigned char>(ch)));
            h.add(sequence.low()); h.add(sequence.high());
        }
        for (const auto& c : l.chunks) {
            h.add(contracts::pack_chunk(c.pos)); h.add(c.generation); h.add(static_cast<std::uint64_t>(c.level)); h.add(c.load); h.add(c.simulation); h.add(c.saved_at); h.add(c.resumes);
            if (c.biomes) {
                h.add(UINT64_MAX);
                h.add(c.biomes.palette().size());
                for (const auto& key : c.biomes.palette()) {
                    h.add(key.size());
                    for (unsigned char ch : key) h.add(ch);
                }
                for (auto cell : c.biomes.cells()) h.add(cell);
            }
            if (c.inhabited_time) {
                h.add(UINT64_MAX - 1);
                h.add(static_cast<std::uint64_t>(c.inhabited_time));
            }
            if (c.structures) {
                h.add(0x7374617274730001ULL);
                h.add(c.structures.digest());
            }
        }
        if (!l.pending_structures.empty()) {
            h.add(0x70726f746f000001ULL);
            h.add(l.pending_structures.size());
            for (const auto& [pos, column] : l.pending_structures) {
                h.add(static_cast<std::uint32_t>(pos.x));
                h.add(static_cast<std::uint32_t>(pos.z));
                h.add(column.digest());
            }
        }
        h.add(l.presences.size());
        for (const auto& p : l.presences) {
            h.add(p.player.hi); h.add(p.player.lo); h.add(p.position); h.add(p.spectator); h.add(p.held);
            if (p.arrival) { h.add(0x4172726976616c01ULL); h.add(p.arrival); }
        }
        h.add(l.blocks.size());
        for (const auto& [p, s] : l.blocks) { h.add(p); h.add(s); }
        h.add(l.block_entities.size());
        for (const auto& [p, be] : l.block_entities) {
            h.add(p); h.add(static_cast<std::uint64_t>(be.kind)); h.add(be.order); h.add(static_cast<std::uint64_t>(be.cooldown)); h.add(be.signal);
            h.add(be.moving); h.add(be.progress); h.add(be.motion); h.add(be.ticked);
            h.add(static_cast<std::uint32_t>(be.lit_time)); h.add(static_cast<std::uint32_t>(be.lit_total));
            h.add(static_cast<std::uint32_t>(be.cook_time)); h.add(static_cast<std::uint32_t>(be.cook_total));
            h.add(be.disabled); h.add(static_cast<std::uint32_t>(be.crafting_ticks));
            h.add(be.levels); h.add(be.primary); h.add(be.secondary); h.add(be.beam);
            h.add(be.viewers.size());
            for (const auto& v : be.viewers) { h.add(v.hi); h.add(v.lo); }
            h.add(be.recipes_used.size());
            for (const auto& [id, count] : be.recipes_used) {
                h.add(id.size());
                for (const char ch : id) h.add(static_cast<std::uint8_t>(ch));
                h.add(static_cast<std::uint32_t>(count));
            }
            h.add(be.components.hash()); h.add(be.saved.hash());
            if (be.loot) {
                h.add(0x4c6f6f7454616201ULL);
                h.add(static_cast<std::uint8_t>(be.loot.table));
                h.add(std::bit_cast<std::uint64_t>(be.loot.seed));
                if (be.loot.table == DeferredLoot::Table::named) {
                    h.add(be.loot.key.size());
                    for (unsigned char c : be.loot.key) h.add(c);
                }
            }
            if (be.program) {
                const auto& cmd = *be.program;
                h.add(UINT64_MAX); h.add(0x434d4442); h.add(cmd.command.size());
                for (unsigned char c : cmd.command) h.add(c);
                h.add(static_cast<std::uint32_t>(cmd.success)); h.add(static_cast<std::uint64_t>(cmd.last));
                h.add(cmd.name.hash()); h.add(cmd.output.hash());
                h.add(cmd.track); h.add(cmd.remember); h.add(cmd.automatic);
                h.add(cmd.powered); h.add(cmd.condition);
            }
            if (be.editor) {
                h.add(UINT64_MAX); h.add(0x45444954);
                const auto bytes = contracts::editor::encode(be.editor);
                h.add(bytes.size());
                for (auto byte : bytes) h.add(std::to_integer<std::uint8_t>(byte));
            }
            if (be.gateway) {
                const auto& g = *be.gateway;
                h.add(UINT64_MAX); h.add(0x47415445); h.add(static_cast<std::uint64_t>(g.age));
                h.add(g.exit.has_value());
                if (g.exit) h.add(*g.exit);
                h.add(g.exact); h.add(g.cooldown);
            }
            if (be.trial) {
                h.add(UINT64_MAX); h.add(be.trial.vault() ? 0x5641554c : 0x54524941);
                const auto bytes = contracts::trial::encode(be.trial);
                h.add(bytes.size());
                for (auto byte : bytes) h.add(std::to_integer<std::uint8_t>(byte));
            }
            if (be.conduit) {
                h.add(UINT64_MAX); h.add(0x434f4e44);
                h.add(be.conduit->active); h.add(be.conduit->short_after);
                h.add(be.conduit->target.has_value());
                if (const auto& id = be.conduit->target) { h.add(id->high); h.add(id->low); }
            }
            if (be.catalyst) {
                h.add(UINT64_MAX); h.add(0x43415441); h.add(be.catalyst->size());
                for (const auto& cursor : *be.catalyst) {
                    h.add(cursor.pos); h.add(cursor.charge); h.add(cursor.update_delay); h.add(cursor.decay_delay);
                    h.add(cursor.faces.value_or(0xff));
                }
            }
            if (be.shrieker) {
                h.add(0x53687269656b0001ULL);
                h.add(be.shrieker->warning);
                h.add(be.shrieker->pending.has_value());
                if (const auto& pending = be.shrieker->pending) {
                    const auto& signal = pending->signal;
                    h.add(std::to_underlying(signal.event));
                    h.add(contracts::double_bits(signal.origin.x));
                    h.add(contracts::double_bits(signal.origin.y));
                    h.add(contracts::double_bits(signal.origin.z));
                    h.add(signal.source.high);
                    h.add(signal.source.low);
                    h.add(signal.projectile_owner.high);
                    h.add(signal.projectile_owner.low);
                    h.add(std::bit_cast<std::uint32_t>(pending->distance));
                    h.add(pending->tick);
                    h.add(pending->delay);
                }
            }
            if (be.sensor) {
                h.add(0x53656e736f720001ULL);
                h.add(be.sensor->calibrated);
                h.add(be.sensor->last);
                h.add(be.sensor->pending.has_value());
                if (const auto& pending = be.sensor->pending) {
                    const auto& signal = pending->signal;
                    h.add(std::to_underlying(signal.event));
                    h.add(contracts::double_bits(signal.origin.x));
                    h.add(contracts::double_bits(signal.origin.y));
                    h.add(contracts::double_bits(signal.origin.z));
                    h.add(signal.source.high);
                    h.add(signal.source.low);
                    h.add(signal.projectile_owner.high);
                    h.add(signal.projectile_owner.low);
                    h.add(std::bit_cast<std::uint32_t>(pending->distance));
                    h.add(pending->tick);
                    h.add(pending->delay);
                }
            }
            if (be.sign) {
                h.add(0x5369676e54657801ULL);
                h.add(be.sign->waxed);
                h.add(be.sign->hanging);
                h.add(be.sign->editor.hi);
                h.add(be.sign->editor.lo);
                for (const auto* side : {&be.sign->front, &be.sign->back}) {
                    h.add(side->color);
                    h.add(side->glowing);
                    for (const auto& line : side->lines) {
                        h.add(line.size());
                        for (unsigned char c : line) h.add(c);
                    }
                }
            }
            if (be.campfire) {
                h.add(0x43616d7046697201ULL);
                for (auto v : be.campfire->progress) h.add(std::bit_cast<std::uint32_t>(v));
                for (auto v : be.campfire->total) h.add(std::bit_cast<std::uint32_t>(v));
            }
            if (be.heart) {
                const auto& link = *be.heart;
                h.add(0x50616c6548656172ULL);
                h.add(link.high); h.add(link.low); h.add(link.absent);
                h.add(link.pulse); h.add(link.check); h.add(link.power);
            }
            if (be.hive) {
                h.add(0x4265656869766501ULL);
                for (auto octet : contracts::apiary::encode(be.hive)) h.add(std::to_integer<std::uint8_t>(octet));
            }
            if (be.treasure) {
                const auto& t = *be.treasure;
                h.add(0x4272757368417201ULL);
                h.add(contracts::pack_stack(t.item)); h.add(t.item.components.hash());
                h.add(t.table.size());
                for (unsigned char c : t.table) h.add(c);
                h.add(std::bit_cast<std::uint64_t>(t.seed));
                h.add(t.strokes); h.add(t.face ? 1 + static_cast<unsigned>(*t.face) : 0);
                h.add(t.ready); h.add(t.decay);
            }
            if (be.pot_sherds) {
                h.add(0x4465636f506f7401ULL);
                for (auto item : *be.pot_sherds) h.add(item);
            }
            if (be.jukebox_ticks) {
                h.add(0x4a756b65626f7801ULL);
                h.add(std::bit_cast<std::uint64_t>(*be.jukebox_ticks));
            }
            if (be.spawner) {
                const auto& cage = *be.spawner;
                h.add(UINT64_MAX);
                h.add(cage.code());
                h.add(static_cast<std::uint16_t>(cage.delay));
                h.add(cage.min_delay); h.add(cage.max_delay); h.add(cage.count);
                h.add(cage.nearby); h.add(cage.activation_range); h.add(cage.spawn_range);
                if (be.plan) {
                    const auto bytes = contracts::cage_plan::encode(be.plan);
                    h.add(0x706c616eULL); h.add(bytes.size());
                    for (auto byte : bytes) h.add(std::to_integer<std::uint8_t>(byte));
                }
            }
            for (const auto& s : be.slots) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        }
        h.add(l.entities.size());
        for (const auto& e : l.entities) {
            const auto fields = e.fields();
            if (const auto& link = fields.leash) {
                h.add(0x437265614c656164ULL);
                h.add(link->holder.high); h.add(link->holder.low);
                h.add(link->fence.has_value()); if (link->fence) h.add(*link->fence);
                h.add(link->home.has_value()); if (link->home) h.add(*link->home);
                h.add(link->missing); h.add(link->fence_age);
            }
            if (!fields.attributes.empty()) {
                h.add(0x6174747269627574ULL);
                h.add(std::bit_cast<std::uint32_t>(fields.raised_health));
                hash_attributes(fields.attributes);
            }
            if (e.village_family() || e.kind == EntityKind::wandering_trader) add_village(h, e.resident());
            if (e.kind == EntityKind::wandering_trader) h.add(e.mob().equipped().drink);
            h.add(e.id.value);
            if (d.entity_namespace) { h.add(e.uuid.high); h.add(e.uuid.low); }
            h.add(static_cast<std::uint64_t>(e.kind)); h.add(e.position); h.add(e.velocity); h.add(contracts::pack_stack(fields.stack));
            h.add(fields.stack.components.hash());
            h.add(e.tick_count); h.add(static_cast<std::uint32_t>(fields.age)); h.add(e.last_tick); h.add(e.on_ground); h.add(fields.pickup_delay);
            hash_locator(e.locator.read());
            hash_labels(e.labels);
            if (const auto& riders = e.aboard.read().seats; !riders.empty()) {
                h.add(0x5269646572734f6eULL);
                h.add(riders.size());
                for (const auto& seat : riders) { h.add(seat.player.hi); h.add(seat.player.lo); h.add(seat.creature.value); }
            }
            if (const auto& more = e.extras.read(); more.active()) {
                h.add(0x4578747261734279ULL);
                h.add(more.flags);
            }
            if (const auto& walk = e.footsteps; walk.active()) {
                h.add(0x464f4f5453544550ULL);
                h.add(static_cast<std::uint32_t>(walk.cell.x));
                h.add(static_cast<std::uint32_t>(walk.cell.y));
                h.add(static_cast<std::uint32_t>(walk.cell.z));
                h.add(walk.frost); h.add(walk.soul); h.add(walk.traction);
            }
            if (fields.cancel_drop || !fields.drop_item) {
                h.add(0x43616e63656c4601ULL);
                h.add(fields.cancel_drop); h.add(fields.drop_item);
            }
            h.add(e.returns); h.add(fields.carried.raw()); h.add(fields.fall_time); h.add(static_cast<std::uint32_t>(fields.fuse)); h.add(static_cast<std::uint32_t>(fields.health));
            if (fields.lit_by != entity::Uuid{}) {
                h.add(0x546e744c69744279ULL);
                h.add(fields.lit_by.high); h.add(fields.lit_by.low);
            }
            if (e.air != damage::max_air) {
                h.add(0x4372656174416972ULL);
                h.add(static_cast<std::uint32_t>(e.air));
            }
            if (e.frozen_ticks) {
                h.add(0x437265617446727aULL);
                h.add(static_cast<std::uint32_t>(e.frozen_ticks));
            }
            if (e.contact.present()) {
                h.add(0x4372656174447267ULL);
                h.add(static_cast<unsigned>(e.contact.drag));
                h.add(e.contact.frost_modifier);
            }
            // Wounded bodies already include fire in their injury word.
            if (fields.animal && !fields.animal->injury.active() && fields.animal->timers.arrow_fire) {
                h.add(0x4372656174466972ULL);
                h.add(fields.animal->timers.arrow_fire);
            }
            if (e.has_ground_body() && e.hostile_mob().spawn_guard) {
                h.add(0x5472617047756172ULL);
                h.add(e.hostile_mob().spawn_guard);
            }
            if (e.undead_family() && e.undead().archived()) {
                h.add(0x556e646561644172ULL);
                h.add(e.undead().cooled);
                h.add(e.undead().spawn_guard);
                for (const auto id : e.undead().attributes) h.add(id);
            }
            if (e.undead_family() && e.undead().arrival()) {
                h.add(0x4172726976616c02ULL);
                h.add(e.undead().arrival());
            }
            if (e.undead_family() && e.undead().has_extra_flags()) {
                const auto& body = e.undead();
                h.add(0x556e64656164466cULL);
                h.add(body.silent);
                h.add(body.glowing);
                h.add(body.invulnerable);
            }
            if (const auto& route = fields.roam) {
                h.add(0x47726f756e645201ULL);
                h.add(route->goal.x);
                h.add(route->goal.y);
                h.add(route->goal.z);
                h.add(route->started);
                h.add(route->heading);
            }
            if (const auto& display = fields.animal_name; display.present()) {
                h.add(0x416e696d4e616d65ULL);
                h.add(display.text.hash());
                h.add(display.visible);
                h.add(display.persistent);
            }
            if (const auto& traits = fields.animal_traits; traits.present()) {
                h.add(0x416e696d616c5472ULL);
                h.add(traits.mobile);
                h.add(traits.persistent);
                h.add(traits.left_handed);
                h.add(traits.follow_bonus.has_value());
                if (traits.follow_bonus) h.add(std::bit_cast<std::uint64_t>(*traits.follow_bonus));
                if (traits.angles() || traits.held_motion || traits.floating) {
                    h.add(0x416e696d506f7365ULL);
                    h.add(traits.angles());
                    h.add(traits.held_motion);
                    h.add(traits.floating);
                }
            }
            if (const auto& profile = fields.animal_profile; profile.present()) {
                h.add(0x46726f7a656e4661ULL);
                h.add(profile.detached);
                h.add(profile.speed_base);
                if (profile.high_hit) h.add(std::bit_cast<std::uint32_t>(profile.high_hit));
                h.add(profile.expired_poison.has_value());
                if (const auto& poison = profile.expired_poison) {
                    h.add(static_cast<std::uint32_t>(poison->amplifier));
                    h.add(poison->ambient);
                    h.add(poison->particles);
                    h.add(poison->icon);
                }
            }
            if (const auto& source = fields.animal_attacker; source.present()) {
                h.add(source.live_769 ? 0x4875727453726332ULL : 0x4875727453726331ULL);
                h.add(source.owner.hi);
                h.add(source.owner.lo);
                h.add(static_cast<std::uint32_t>(source.player_stamp));
                h.add(static_cast<std::uint32_t>(source.mob_stamp));
                h.add(static_cast<std::uint32_t>(source.previous_stamp));
                h.add(source.player);
                h.add(source.mob);
                h.add(source.loading);
            }
            if (fields.animal && fields.animal->restored_hurt) {
                h.add(0x48757274416e766cULL);
                h.add(fields.animal->restored_hurt);
            }
            const auto credit = fields.animal ? fields.animal->player_credit :
                                fields.endermite ? fields.endermite->player_credit : 0;
            if (credit) {
                h.add(0x506c617965725850ULL);
                h.add(static_cast<std::uint8_t>(credit));
            }
            if (!fields.splash_effects.empty()) {
                for (int i = 0; i < 11; ++i) h.add(UINT64_MAX);
                hash_effects(fields.splash_effects);
            }
            const auto tags = fields.tags();
            if (!tags.empty()) {
                h.add(0x5461674e616d6573ULL);
                h.add(tags.size());
                for (const auto& tag : tags) {
                    h.add(tag.size());
                    for (unsigned char c : tag) h.add(c);
                }
            }
            if (const auto& fish = fields.fish) {
                h.add(0x4669736854616701ULL);
                h.add(fish->follow_bonus.has_value());
                if (fish->follow_bonus) h.add(std::bit_cast<std::uint64_t>(*fish->follow_bonus));
                for (const auto value : {fish->yaw, fish->pitch, fish->head_yaw, fish->health, fish->last_hit})
                    h.add(std::bit_cast<std::uint32_t>(value));
                h.add(static_cast<std::uint32_t>(fish->variant));
                h.add(std::bit_cast<std::uint16_t>(fish->fire));
                h.add(fish->idle_ticks);
                h.add(fish->hurt_time);
                h.add(fish->death_time);
                h.add(fish->player_credit);
                h.add(fish->restored_hurt);
                h.add(fish->puff);
                h.add(fish->inflate_ticks);
                h.add(fish->deflate_ticks);
                h.add(fish->from_bucket);
                h.add(fish->no_ai);
                h.add(fish->no_gravity);
                h.add(fish->persistent);
                h.add(fish->left_handed);
                h.add(fish->silent);
                h.add(fish->invulnerable);
                h.add(fish->glowing);
                h.add(fish->speed_attribute);
                h.add(fish->zero_chances);
                if (const auto& moving = fish->activity; moving.present()) {
                    h.add(0x4669736850617468ULL);
                    h.add(moving.leader.value);
                    for (const auto p : {moving.target, moving.waypoint}) {
                        h.add(static_cast<std::uint32_t>(p.x));
                        h.add(static_cast<std::uint32_t>(p.y));
                        h.add(static_cast<std::uint32_t>(p.z));
                    }
                    h.add(std::bit_cast<std::uint32_t>(moving.speed));
                    h.add(static_cast<std::uint8_t>(moving.goal));
                    h.add(moving.path_ticks);
                    h.add(moving.repath_ticks);
                    h.add(moving.school_delay);
                }
            }
            if (const auto& dragon = fields.dragon) {
                h.add(0x447261676f6e0001ULL);
                DragonState::visit(dragon->read(), [&]<class T>(T value) {
                    if constexpr (std::is_same_v<T, float>) h.add(std::bit_cast<std::uint32_t>(value));
                    else if constexpr (std::is_same_v<T, double>) h.add(std::bit_cast<std::uint64_t>(value));
                    else h.add(static_cast<std::uint64_t>(value));
                    return true;
                });
            }
            if (const auto& gem = fields.crystal) {
                h.add(0x4372797374616c01ULL);
                h.add(std::bit_cast<std::uint32_t>(gem->yaw));
                h.add(std::bit_cast<std::uint32_t>(gem->pitch));
                h.add(gem->bottom);
                h.add(gem->invulnerable);
                h.add(bool(gem->beam));
                if (gem->beam) {
                    h.add(static_cast<std::uint32_t>(gem->beam->x));
                    h.add(static_cast<std::uint32_t>(gem->beam->y));
                    h.add(static_cast<std::uint32_t>(gem->beam->z));
                }
            }
            if (const auto& bolt = fields.lightning) {
                h.add(0x4c696768746e6701ULL);
                h.add(std::bit_cast<std::uint32_t>(bolt->yaw));
                h.add(static_cast<std::uint8_t>(bolt->life));
                h.add(bolt->flashes);
                if (bolt->visual) h.add(true);
            }
            if (const auto& t = fields.trident) {
                h.add(0x54726964656e7401ULL);
                h.add(t->owner.hi);
                h.add(t->owner.lo);
                h.add(t->mob_owner.high);
                h.add(t->mob_owner.low);
                h.add(contracts::pack_stack(t->projectile));
                h.add(t->projectile.components.hash());
                h.add(t->last_impact.raw());
                h.add(static_cast<std::uint32_t>(t->life));
                h.add(static_cast<std::uint32_t>(t->fire));
                h.add(std::bit_cast<std::uint32_t>(t->yaw));
                h.add(std::bit_cast<std::uint32_t>(t->pitch));
                h.add(t->shake);
                h.add(t->pickup);
                h.add(t->embedded_ticks);
                h.add(t->left_owner);
                h.add(t->in_ground);
                h.add(t->dealt_damage);
                h.add(t->launched);
                h.add(t->returning);
                if (t->ownerless || !t->tags.values().empty()) {
                    h.add(0x54726964656e7402ULL);
                    h.add(t->ownerless);
                    h.add(t->tags.values().size());
                    for (const auto& tag : t->tags.values()) {
                        h.add(tag.size());
                        for (unsigned char c : tag) h.add(c);
                    }
                }
            }
            if (const auto& r = fields.rocket) {
                h.add(0x46697265776f726bULL);
                h.add(r->owner.hi);
                h.add(r->owner.lo);
                h.add(contracts::pack_stack(r->projectile));
                h.add(r->projectile.components.hash());
                h.add(r->angled);
                h.add(r->left_owner);
                h.add(std::bit_cast<std::uint32_t>(r->yaw));
                h.add(std::bit_cast<std::uint32_t>(r->pitch));
                h.add(static_cast<std::uint32_t>(r->life));
                h.add(static_cast<std::uint32_t>(r->lifetime));
                h.add(r->explosions);
                if (r->attached) h.add(0x426f6f7374657201ULL);
                if (r->launch) {
                    h.add(0x526f636b65744e42ULL);
                    h.add(r->launch->launched);
                    h.add(static_cast<std::uint16_t>(r->launch->fire));
                }
            }
            const auto add_activity = [&](const HostileActivity& a) {
                h.add(a.target.hi);
                h.add(a.target.lo);
                h.add(std::bit_cast<std::uint32_t>(a.last_hit));
                h.add(a.idle_ticks);
                h.add(a.attack_delay);
                h.add(a.unseen);
                h.add(a.search_delay);
                h.add(a.waypoint);
                h.add(a.arrow_fire);
                if (a.victim != entity::Uuid{}) {
                    h.add(0x76696374696dULL); h.add(a.victim.high); h.add(a.victim.low);
                }
            };
            if (const auto& f = fields.fishing) {
                h.add(0x4669736801ULL);
                h.add(f->owner.hi); h.add(f->owner.lo);
                h.add(f->target_player.hi); h.add(f->target_player.lo); h.add(f->target.value);
                h.add(std::bit_cast<std::uint32_t>(f->yaw)); h.add(std::bit_cast<std::uint32_t>(f->pitch));
                h.add(std::bit_cast<std::uint32_t>(f->angle));
                h.add(f->wait); h.add(f->approach); h.add(f->nibble); h.add(f->ground_ticks);
                h.add(f->out_of_water); h.add(f->luck); h.add(f->lure);
                h.add(static_cast<std::uint8_t>(f->state)); h.add(f->open_water); h.add(f->left_owner); h.add(f->submerged);
            }
            if (const auto& f = fields.fireball) {
                h.add(0x4669726542616c6cULL);
                h.add(f->owner.high); h.add(f->owner.low);
                h.add(contracts::pack_stack(f->item)); h.add(f->item.components.hash());
                h.add(std::bit_cast<std::uint64_t>(f->acceleration));
                if (const auto& g = f->guidance.read(); g != contracts::BulletGuidance{}) {
                    h.add(0x677569646564ULL);
                    h.add(g.target.hi); h.add(g.target.lo);
                    h.add(g.steps); h.add(g.direction);
                    for (double value : {g.delta.x, g.delta.y, g.delta.z})
                        h.add(std::bit_cast<std::uint64_t>(value));
                }
                h.add(std::bit_cast<std::uint32_t>(f->yaw)); h.add(std::bit_cast<std::uint32_t>(f->pitch));
                h.add(std::bit_cast<std::uint16_t>(f->fire)); h.add(f->power);
                h.add(f->launched); h.add(f->left_owner); h.add(f->in_water);
                h.add(f->silent); h.add(f->invulnerable); h.add(f->no_gravity); h.add(f->glowing);
            }
            if (const auto& j = fields.exhibit) {
                h.add(0x6578686962697401ULL);
                j->object.digest(h);
            }
            if (const auto& j = fields.hanging) {
                const auto& a = j->object;
                h.add(0x68616e67696e6701ULL);
                h.add(a.cell.x); h.add(a.cell.y); h.add(a.cell.z); h.add(std::to_underlying(a.face));
                h.add(contracts::pack_stack(a.item)); h.add(a.item.components.hash());
                h.add(std::bit_cast<std::uint32_t>(a.chance));
                h.add(a.variant); h.add(a.rotation); h.add(a.flags()); h.add(j->support_ticks);
            }
            if (const auto& j = fields.fangs) {
                h.add(0x46616e6773ULL);
                h.add(j->owner.high); h.add(j->owner.low);
                h.add(std::bit_cast<std::uint32_t>(j->warmup)); h.add(j->active);
                h.add(std::bit_cast<std::uint32_t>(j->yaw)); h.add(std::bit_cast<std::uint32_t>(j->pitch));
                h.add(j->silent); h.add(j->invulnerable); h.add(j->no_gravity); h.add(j->glowing);
            }
            if (const auto& o = fields.eye) {
                h.add(0x656e646572657965ULL);
                h.add(contracts::pack_stack(o->item)); h.add(o->item.components.hash());
                h.add(o->aim); h.add(o->survives); h.add(o->guided);
                h.add(std::bit_cast<std::uint32_t>(o->yaw)); h.add(std::bit_cast<std::uint32_t>(o->pitch));
                h.add(o->silent); h.add(o->invulnerable); h.add(o->no_gravity); h.add(o->glowing);
            }
            if (const auto& o = fields.ominous_item) {
                h.add(0x4f6d656e4974656dULL);
                h.add(contracts::pack_stack(o->item)); h.add(o->item.components.hash());
                h.add(std::bit_cast<std::uint64_t>(o->after));
                h.add(std::bit_cast<std::uint32_t>(o->yaw)); h.add(std::bit_cast<std::uint32_t>(o->pitch));
                h.add(o->silent); h.add(o->invulnerable); h.add(o->no_gravity); h.add(o->glowing);
            }
            if (fields.splash_lingering) h.add(0x4c696e675468726fULL);
            if (const auto& cloud = fields.area_cloud) {
                if (cloud->lingering()) {
                    const auto& dose = cloud->potion.read();
                    h.add(0x4c696e67436c6f75ULL);
                    h.add(dose.owner.hi); h.add(dose.owner.lo); h.add(dose.color);
                    h.add(contracts::pack_stack(dose.potion)); h.add(dose.potion.components.hash());
                }
                h.add(0x436c6f756401ULL);
                if (cloud->dragon_breath()) {
                    h.add(0x44726167436c6f75ULL);
                    h.add(std::to_underlying(cloud->dragon_mode));
                    h.add(cloud->dragon_owner.high); h.add(cloud->dragon_owner.low);
                }
                h.add(cloud->age);
                h.add(std::bit_cast<std::uint32_t>(cloud->radius));
                hash_effects(cloud->effects);
                h.add(cloud->victims.size());
                for (const auto& v : cloud->victims) {
                    h.add(v.player); h.add(v.high); h.add(v.low); h.add(v.until);
                }
            }
            if (const auto& mob = fields.mob) {
                h.add(0x47726f756e640001ULL);
                h.add(mob->follow_bonus.has_value());
                if (mob->follow_bonus) h.add(std::bit_cast<std::uint64_t>(*mob->follow_bonus));
                for (auto value : {mob->yaw, mob->pitch, mob->head_yaw, mob->health})
                    h.add(std::bit_cast<std::uint32_t>(value));
                h.add(mob->hurt_time);
                h.add(mob->death_time);
                h.add(mob->player_credit);
                h.add(mob->no_ai);
                h.add(mob->no_gravity);
                h.add(mob->persistent);
                h.add(mob->left_handed);
                h.add(mob->silent);
                h.add(mob->invulnerable);
                h.add(mob->glowing);
                h.add(mob->victim.high);
                h.add(mob->victim.low);
                h.add(mob->angry_at.hi);
                h.add(mob->angry_at.lo);
                h.add(mob->anger_time);
                h.add(mob->wake_ticks);
                h.add(mob->player_created);
                if (mob->slime.size) {
                    h.add(mob->slime.size);
                    h.add(mob->slime.jump_delay);
                    h.add(mob->slime.turn_delay);
                    h.add(mob->slime.was_on_ground);
                }
                if (fields.mob_type == EntityKind::cat) {
                    const auto& cat = mob->cat();
                    const auto& c = cat.profile;
                    h.add(static_cast<std::uint8_t>(c.variant)); h.add(c.collar); h.add(c.sitting);
                    h.add(c.owner.has_value());
                    if (c.owner) { h.add(c.owner->hi); h.add(c.owner->lo); }
                    h.add(static_cast<std::uint32_t>(c.age)); h.add(static_cast<std::uint32_t>(c.forced_age));
                    h.add(c.in_love); h.add(c.love_cause.has_value());
                    if (c.love_cause) { h.add(c.love_cause->hi); h.add(c.love_cause->lo); }
                    h.add(cat.mate.high); h.add(cat.mate.low);
                    h.add(cat.courtship); h.add(cat.follow_delay); h.add(cat.flee_ticks);
                    h.add(cat.sitting_pose); h.add(cat.crouching); h.add(cat.sprinting);
                    h.add(cat.restored_hurt); h.add(cat.speed_attribute); h.add(cat.cooled);
                }
                if (equipped_kind(fields.mob_type)) add_equipment(h, mob->equipped(), ground_species(fields.mob_type));
                if (fields.mob_type == EntityKind::breeze) {
                    const auto& a = mob->breeze();
                    h.add(a.landing.has_value());
                    if (a.landing) { h.add(a.landing->x); h.add(a.landing->y); h.add(a.landing->z); }
                    h.add(a.jump_cooldown); h.add(a.shoot); h.add(a.charging); h.add(a.recovering);
                    h.add(a.shoot_cooldown); h.add(a.inhaling); h.add(a.sliding);
                    h.add(a.restored_hurt); h.add(a.speed_attribute); h.add(a.cooled); h.add(a.reversed_attributes);
                }
                if (fields.mob_type == EntityKind::witch) {
                    const auto& w = mob->witch();
                    h.add(static_cast<std::uint8_t>(w.drink)); h.add(w.remaining); h.add(w.next_throw); h.add(w.seen);
                    h.add(w.can_join_raid); h.add(w.restored_hurt); h.add(w.speed_attribute); h.add(w.cooled);
                }
                if (fields.mob_type == EntityKind::blaze || fields.mob_type == EntityKind::ghast) {
                    const auto& a = mob->airborne();
                    h.add(a.power); h.add(a.volley); h.add(a.next_shot); h.add(a.charge);
                    h.add(a.restored_hurt); h.add(a.speed_attribute); h.add(a.cooled);
                    h.add(a.move_delay); h.add(a.height_delay); h.add(std::bit_cast<std::uint32_t>(a.height_offset));
                    h.add(a.destination.has_value());
                    if (a.destination) {
                        h.add(std::bit_cast<std::uint64_t>(a.destination->x));
                        h.add(std::bit_cast<std::uint64_t>(a.destination->y));
                        h.add(std::bit_cast<std::uint64_t>(a.destination->z));
                    }
                }
                if (fields.mob_type == EntityKind::warden) {
                    const auto& w = mob->warden.read();
                    h.add(w.dig_cooldown); h.add(w.sonic_cooldown); h.add(w.sniff_cooldown);
                    h.add(w.vibration_cooldown); h.add(w.projectile_cooldown); h.add(w.touch_cooldown);
                    h.add(w.disturbance_ticks);
                    h.add(w.disturbance.x); h.add(w.disturbance.y); h.add(w.disturbance.z);
                    h.add(w.visible_anger); h.add(std::to_underlying(w.action)); h.add(w.action_ticks);
                    h.add(w.suspects.size());
                    for (const auto& suspect : w.suspects) {
                        h.add(suspect.uuid.high); h.add(suspect.uuid.low); h.add(suspect.anger);
                    }
                    h.add(w.pending.has_value());
                    if (w.pending) {
                        const auto& p = *w.pending;
                        h.add(std::to_underlying(p.signal.event));
                        for (auto d : {p.signal.origin.x, p.signal.origin.y, p.signal.origin.z})
                            h.add(std::bit_cast<std::uint64_t>(d));
                        h.add(p.signal.source.high); h.add(p.signal.source.low);
                        h.add(p.signal.projectile_owner.high); h.add(p.signal.projectile_owner.low);
                        h.add(std::bit_cast<std::uint32_t>(p.distance)); h.add(p.tick); h.add(p.delay);
                    }
                }
                if (fields.mob_type == EntityKind::enderman) {
                    h.add(mob->enderman.carried.raw());
                    h.add(mob->enderman.gaze_ticks);
                    h.add(mob->enderman.chase_ticks);
                    h.add(mob->enderman.stared);
                    h.add(mob->enderman.aggressive);
                    if (mob->enderman.restored_hurt) h.add(mob->enderman.restored_hurt);
                }
                add_activity(mob->activity);
            }
            if (const auto& mob = fields.spider) {
                h.add(0x5370696465720001ULL);
                h.add(mob->follow_bonus.has_value());
                if (mob->follow_bonus) h.add(std::bit_cast<std::uint64_t>(*mob->follow_bonus));
                for (auto value : {mob->yaw, mob->pitch, mob->head_yaw, mob->health})
                    h.add(std::bit_cast<std::uint32_t>(value));
                h.add(mob->hurt_time);
                h.add(mob->death_time);
                h.add(mob->player_credit);
                h.add(mob->no_ai);
                h.add(mob->no_gravity);
                h.add(mob->persistent);
                h.add(mob->left_handed);
                h.add(mob->silent);
                h.add(mob->invulnerable);
                h.add(mob->glowing);
                h.add(mob->climbing);
                add_activity(mob->activity);
            }
            if (const auto& mob = fields.creeper) {
                h.add(0x4372656570657201ULL);
                h.add(mob->follow_bonus.has_value());
                if (mob->follow_bonus) h.add(std::bit_cast<std::uint64_t>(*mob->follow_bonus));
                for (auto value : {mob->yaw, mob->pitch, mob->head_yaw, mob->health})
                    h.add(std::bit_cast<std::uint32_t>(value));
                h.add(std::bit_cast<std::uint16_t>(mob->fuse));
                h.add(mob->swell);
                h.add(std::bit_cast<std::uint8_t>(mob->swell_dir));
                h.add(mob->explosion_radius);
                h.add(mob->hurt_time);
                h.add(mob->death_time);
                h.add(mob->player_credit);
                h.add(mob->no_ai);
                h.add(mob->no_gravity);
                h.add(mob->persistent);
                h.add(mob->left_handed);
                h.add(mob->silent);
                h.add(mob->invulnerable);
                h.add(mob->glowing);
                h.add(mob->powered);
                h.add(mob->ignited);
                add_activity(mob->activity);
            }
            const auto add_undead = [&](const UndeadPayload* z) {
                h.add(std::bit_cast<std::uint32_t>(z->yaw));
                h.add(std::bit_cast<std::uint32_t>(z->pitch));
                h.add(std::bit_cast<std::uint32_t>(z->head_yaw));
                h.add(std::bit_cast<std::uint32_t>(z->health));
                h.add(z->hurt_time);
                h.add(z->death_time);
                h.add(z->player_credit);
                h.add(z->restored_hurt);
                if (fields.zombie) h.add(fields.zombie->baby);
                h.add(z->no_ai);
                h.add(z->no_gravity);
                h.add(z->persistent);
                h.add(z->left_handed);
                h.add(z->can_pick_up_loot);
                if (fields.zombie) h.add(fields.zombie->can_break_doors);
                h.add(z->aggressive);
                if (fields.zombie) {
                    h.add(static_cast<std::uint32_t>(fields.zombie->in_water_time));
                    h.add(static_cast<std::uint32_t>(fields.zombie->conversion_time));
                }
                h.add(z->loadout.present());
                if (z->loadout.present()) {
                    const auto& p = z->loadout.get();
                    for (std::size_t i = 0; i < p.equipment.size(); ++i) {
                        const auto& item = p.equipment[i];
                        h.add(contracts::pack_stack(item));
                        h.add(item.components.hash());
                        h.add(std::bit_cast<std::uint32_t>(p.drop_chances[i]));
                    }
                    for (const auto value : {p.follow_bonus, p.knockback_bonus, p.reinforcements}) {
                        h.add(value.has_value());
                        if (value) h.add(std::bit_cast<std::uint64_t>(*value));
                    }
                }
                add_activity(z->activity);
            };
            if (const auto& skeleton = fields.skeleton) {
                h.add(0x536b656c65746f6eULL);
                h.add(static_cast<unsigned>(fields.skeleton_type));
                add_undead(&*skeleton);
                h.add(static_cast<std::uint32_t>(skeleton->in_snow_time));
                h.add(static_cast<std::uint32_t>(skeleton->conversion_time));
                h.add(skeleton->draw);
                h.add(skeleton->shot_delay);
                h.add(skeleton->sight_ticks);
                h.add(skeleton->sheared);
            }
            if (const auto& z = fields.zombie) {
                h.add(fields.drowned ? 0x44726f776e656401ULL :
                      fields.husk ? 0x4875736b00000001ULL : 0x5a6f6d6269650001ULL);
                add_undead(&*z);
                if (const auto& p = fields.piglin) {
                    h.add(0x5069676c696e0001ULL);
                    h.add(p->angry_at.hi);
                    h.add(p->angry_at.lo);
                    h.add(static_cast<std::uint32_t>(p->anger_time));
                    h.add(p->sound_delay);
                    h.add(p->alert_delay);
                    h.add(p->pending);
                    h.add(p->angry_speed);
                }
                if (z->throw_delay || z->sight_ticks) {
                    h.add(0x54726964656e7441ULL);
                    h.add(z->throw_delay);
                    h.add(z->sight_ticks);
                }
            }
            if (const auto& mite = fields.endermite) {
                h.add(0x456e646d69746501ULL);
                h.add(mite->lifetime);
                h.add(std::bit_cast<std::uint32_t>(mite->yaw));
                h.add(std::bit_cast<std::uint32_t>(mite->pitch));
                h.add(std::bit_cast<std::uint32_t>(mite->head_yaw));
                h.add(std::bit_cast<std::uint32_t>(mite->health));
                h.add(mite->hurt_time);
                h.add(mite->death_time);
                if (const auto& t = mite->traits; t.present()) {
                    h.add(0x456e646d69746503ULL);
                    h.add(t.no_ai);
                    h.add(t.no_gravity);
                    h.add(t.persistent);
                    h.add(t.left_handed);
                    h.add(t.restored_hurt);
                    h.add(t.extended_lifetime.has_value());
                    if (t.extended_lifetime) h.add(static_cast<std::uint32_t>(*t.extended_lifetime));
                    h.add(t.follow_bonus.has_value());
                    if (t.follow_bonus) h.add(std::bit_cast<std::uint64_t>(*t.follow_bonus));
                }
                if (mite->active()) {
                    h.add(0x456e646d69746502ULL);
                    add_activity(mite->activity);
                }
            }
            if (const auto& ball = fields.player_splash ? fields.player_splash :
                                   fields.player_bottle ? fields.player_bottle :
                                   fields.player_pearl ? fields.player_pearl :
                                   fields.player_egg ? fields.player_egg : fields.player_snowball) {
                h.add(fields.player_splash ? 0x53706c6173685074ULL :
                      fields.player_bottle ? 0x5870426f74746c65ULL :
                      fields.player_pearl ? 0x456e64506561726cULL :
                      fields.player_egg ? 0x5468726f77456767ULL : 0x536e6f7762616c6cULL);
                h.add(ball->owner.hi);
                h.add(ball->owner.lo);
                h.add(std::bit_cast<std::uint32_t>(ball->yaw));
                h.add(std::bit_cast<std::uint32_t>(ball->pitch));
                h.add(ball->left_owner);
                if (ball->ownerless) {
                    h.add(0x556e6f776e656454ULL);
                    h.add(ball->launched);
                    if (ball->extinguished) h.add(0x5468726f77466972ULL);
                }
                if (fields.throwable_mob != entity::Uuid{}) {
                    h.add(0x53706c6173684d62ULL);
                    h.add(fields.throwable_mob.high); h.add(fields.throwable_mob.low);
                    h.add(ball->launched); h.add(ball->extinguished);
                }
                if (fields.player_pearl) h.add(fields.pearl_ticket_delay);
                if (!ball->projectile.empty()) {
                    h.add(contracts::pack_stack(ball->projectile));
                    h.add(ball->projectile.components.hash());
                }
            }
            if (const auto& shot = fields.player_arrow) {
                h.add(0x426f774172726f77ULL);
                h.add(shot->owner.hi);
                h.add(shot->owner.lo);
                h.add(shot->creative_only);
                h.add(shot->critical);
                h.add(shot->shake);
                h.add(shot->left_owner);
                h.add(shot->power);
                h.add(shot->punch);
                h.add(std::bit_cast<std::uint32_t>(shot->yaw));
                h.add(std::bit_cast<std::uint32_t>(shot->pitch));
                if (!shot->projectile.empty()) {
                    h.add(contracts::pack_stack(shot->projectile));
                    h.add(shot->projectile.components.hash());
                }
                if (shot->has_origin) {
                    h.add(0x4172724f7269676eULL);
                    h.add(shot->launched);
                    h.add(shot->last_impact.raw());
                    if (shot->extinguished) h.add(0x4172726f774f7574ULL);
                    if (fields.spectral_duration != 200) {
                        h.add(0x4172726f77476c6fULL);
                        h.add(static_cast<std::uint32_t>(fields.spectral_duration));
                    }
                    if (shot->ownerless) {
                        h.add(0x4172726f774e5043ULL);
                        h.add(shot->pickup_disabled);
                        h.add(shot->recorded_air);
                        if (shot->copies_data) h.add(0x4172726f77436f70ULL);
                        if (fields.arrow_damage != 2.0) {
                            h.add(0x4172726f77446d67ULL);
                            h.add(std::bit_cast<std::uint64_t>(fields.arrow_damage));
                        }
                    }
                    if (shot->mob) {
                        h.add(0x4172726f774d6f62ULL);
                        h.add(std::bit_cast<std::uint64_t>(fields.arrow_damage));
                    }
                    if (!fields.arrow_data.empty()) {
                        h.add(0x4172726f774e4254ULL);
                        h.add(fields.arrow_data.hash());
                    }
                    if (shot->weapon.item == items::bow) {
                        h.add(contracts::pack_stack(shot->weapon));
                        h.add(shot->weapon.components.hash());
                    }
                }
                if (shot->weapon.item == items::crossbow) {
                    h.add(0x43726f7373626f77ULL);
                    h.add(contracts::pack_stack(shot->weapon));
                    h.add(shot->weapon.components.hash());
                    h.add(shot->pierce);
                    h.add(shot->pierced.size());
                    for (const auto id : shot->pierced) h.add(id.value);
                    h.add(shot->pierced_players.size());
                    for (const auto key : shot->pierced_players) {
                        h.add(key.hi);
                        h.add(key.lo);
                    }
                }
            }
            h.add(fields.in_ground); h.add(static_cast<std::uint32_t>(fields.life)); h.add(static_cast<std::uint32_t>(fields.fire));
            h.add(fields.variant); h.add(fields.status); h.add(contracts::double_bits(fields.last_dy)); h.add(fields.in_water);
            h.add(e.piston_tick); h.add(e.piston_push);
            if (e.voice) { h.add(0x766f696365ULL); h.add(e.voice); }
            if (const auto& visit = e.egg_visit; visit.stage != EggVisit::Stage::none) {
                h.add(0x65676773ULL); h.add(visit.nest); h.add(visit.turns); h.add(visit.steps); h.add(std::to_underlying(visit.stage));
            }
            if (e.in_transit()) {
                h.add(UINT64_MAX); h.add(0x47415454); h.add(e.gateway_wait);
                if (e.gateway_cell) h.add(*e.gateway_cell);
                if (e.contact_kind != PortalContactKind::unrecorded) h.add(std::to_underlying(e.contact_kind));
            }
            if (e.place.moved()) {
                h.add(0x506c6163654f7264ULL); h.add(e.place.last); h.add(e.place.tick); h.add(e.place.turn);
            }
            if (fields.cart_input) {
                h.add(0x436172744b657973ULL); h.add(fields.cart_input);
            }
            if (const auto pitch = std::bit_cast<std::uint32_t>(fields.cart_pitch)) {
                h.add(0x4361727454696c74ULL); h.add(pitch);
            }
            h.add(std::bit_cast<std::uint32_t>(fields.yaw)); h.add(fields.flipped); h.add(contracts::double_bits(e.fall_distance));
            h.add(static_cast<std::uint32_t>(fields.experience)); h.add(static_cast<std::uint32_t>(fields.orbs));
            h.add(e.seeded); h.add(e.own_random);
            if (const auto& b = fields.hull; b.present()) {
                h.add(0x426f617448756c6cULL);
                h.add(std::bit_cast<std::uint32_t>(b.pitch));
                h.add(b.invulnerable); h.add(b.silent); h.add(b.glowing); h.add(b.no_gravity);
                h.add(b.name_visible); h.add(b.fresh_fire);
            }
            if (const auto& r = fields.ride; r.active()) {
                h.add(0x426f617452696465ULL);
                h.add(r.paddles); h.add(r.submerged);
                for (auto stroke : r.strokes) h.add(stroke);
                for (auto seat : r.seats) {
                    h.add(seat.player.hi); h.add(seat.player.lo); h.add(seat.creature.value);
                }
            }
            if (const auto& cart = fields.cart) {
                h.add(UINT64_MAX); h.add(0x43415254);
                h.add(std::to_underlying(cart->type));
                h.add(cart->disabled); h.add(cart->reversed); h.add(cart->hurt);
                h.add(std::bit_cast<std::uint32_t>(cart->damage));
                h.add(cart->name.hash()); h.add(cart->slots.size());
                if (cart->loot) {
                    h.add(0x434152544c4f4f54ULL);
                    h.add(std::bit_cast<std::uint64_t>(cart->loot.seed));
                    h.add(cart->loot.key.size());
                    for (unsigned char c : cart->loot.key) h.add(c);
                }
                for (const auto& item : cart->slots) {
                    h.add(contracts::pack_stack(item)); h.add(item.components.hash());
                }
                if (const auto* drive = std::get_if<contracts::FurnaceCart>(&cart->device)) {
                    h.add(static_cast<std::uint16_t>(drive->fuel)); h.add(drive->burning);
                    h.add(std::bit_cast<std::uint64_t>(drive->push_y));
                    h.add(std::bit_cast<std::uint64_t>(drive->push_x)); h.add(std::bit_cast<std::uint64_t>(drive->push_z));
                }
                if (const auto* explosive = std::get_if<contracts::ExplosiveCart>(&cart->device)) {
                    h.add(static_cast<std::uint32_t>(explosive->fuse));
                    h.add(std::bit_cast<std::uint32_t>(explosive->power));
                    h.add(std::bit_cast<std::uint32_t>(explosive->speed_factor));
                }
                if (const auto* program = std::get_if<contracts::CommandCart>(&cart->device)) {
                    const auto& cmd = *program->program;
                    h.add(program->wait); h.add(cmd.command.size());
                    for (unsigned char c : cmd.command) h.add(c);
                    h.add(static_cast<std::uint32_t>(cmd.success)); h.add(static_cast<std::uint64_t>(cmd.last));
                    h.add(cmd.output.hash()); h.add(cmd.track); h.add(cmd.remember);
                }
                if (const auto& cage = cart->cage) {
                    h.add(cage->code()); h.add(static_cast<std::uint16_t>(cage->delay));
                    h.add(cage->min_delay); h.add(cage->max_delay); h.add(cage->count);
                    h.add(cage->nearby); h.add(cage->activation_range); h.add(cage->spawn_range);
                }
            }
            // Leave the entire legacy digest stream unchanged for default angles.
            if (const auto bits = fields.item_rotation.bits()) {
                // Neither the next entity ID nor the tick count can be UINT64_MAX.
                h.add(UINT64_MAX);
                h.add(bits);
            }
            // A zero bit pair is not a rotation extension. Keep old states byte-identical.
            if (fields.command_summon) {
                h.add(UINT64_MAX);
                h.add(0);
            }
            if (fields.item_no_gravity) {
                // A nonfinite angle pair distinct from the portal and summon markers.
                h.add(UINT64_MAX);
                h.add(UINT64_MAX - 1);
            }
            if (fields.item_owner) {
                h.add(UINT64_MAX);
                h.add(UINT64_MAX - 2);
                h.add(fields.item_owner->hi);
                h.add(fields.item_owner->lo);
            }
            if (fields.item_thrower) {
                h.add(UINT64_MAX);
                h.add(UINT64_MAX - 3);
                h.add(fields.item_thrower->high);
                h.add(fields.item_thrower->low);
            }
            if (fields.item_portal.active()) {
                // The second all-ones word cannot be a finite angle pair or an origin flag.
                h.add(UINT64_MAX);
                h.add(UINT64_MAX);
                // Prior records used at most 32 bits. Retain those digest
                // words and distinguish a return from the legacy direction.
                if (fields.item_portal.nether_entry) {
                    h.add(std::uint64_t{1} << 33);
                    h.add(*fields.item_portal.nether_entry);
                }
                h.add((static_cast<std::uint64_t>(fields.item_portal.returning) << 32) |
                      (static_cast<std::uint64_t>(fields.item_portal.cooldown) << 1) | fields.item_portal.pending);
            }
            if (fields.animal) {
                const auto& t = fields.animal->timers;
                h.add(static_cast<std::uint32_t>(t.age));
                h.add(static_cast<std::uint32_t>(t.in_love));
                h.add(t.egg_lay_time.has_value());
                h.add(static_cast<std::uint32_t>(t.egg_lay_time.value_or(0)));
                h.add(t.no_ai);
                h.add(fields.animal->no_gravity);
                if (const auto& brain = fields.animal->activity; brain != animal::BreedActivity{}) {
                    // A feeding sentinel is followed by a 32-bit value.
                    // Two full words also distinguish this from the next ID.
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(static_cast<std::uint8_t>(brain.origin));
                    h.add(static_cast<std::uint8_t>(brain.next));
                    h.add(brain.target.high);
                    h.add(brain.target.low);
                    h.add(brain.elapsed);
                    if (brain.walking() || fields.animal->hatched) {
                        h.add(brain.yaw_bits());
                        h.add(brain.waypoint_code);
                    }
                }
                if (const auto injury = fields.animal->injury; injury.active()) {
                    // After a completed activity record, one full word
                    // and a 32-bit value would introduce feeding instead.
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(injury.damage);
                    h.add(injury.hurt_time);
                    h.add(injury.death_time | (std::uint64_t{injury.landed} << 8) |
                          (std::uint64_t{injury.arrow_damage} << 9) |
                          (std::uint64_t{fields.animal->timers.arrow_fire} << 16));
                }
                if (const auto& l = fields.animal->leisure; l.present()) {
                    h.add(UINT64_MAX); h.add(0x6c656973U); h.add(l.goal); h.add(l.step);
                    h.add(l.company); h.add(l.left); h.add(l.under_way); h.add(l.panic); h.add(std::to_underlying(l.way));
                }
                if (const auto f = fields.animal->food_follow; f.present()) {
                    // Feeding has one sentinel, injury two. A third cannot
                    // be a damage counter or the next entity identity.
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(f.active);
                    h.add(f.cooldown);
                    h.add(f.waypoint);
                }
                if (const auto& r = fields.animal->pig.read(); r.active()) {
                    h.add(UINT64_MAX);
                    h.add(0x50494752U);
                    h.add(contracts::pack_stack(r.saddle)); h.add(r.saddle.components.hash());
                    h.add(r.rider.hi); h.add(r.rider.lo); h.add(r.boost); h.add(r.remaining); h.add(r.drop); h.add(r.silent);
                }
                if (fields.animal->sheared) {
                    // The fourth sentinel cannot be a food-route flag.
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(UINT64_MAX);
                    h.add(true);
                }
                if (const auto remaining = fields.animal->timers.grazing) {
                    // Longer than the optional coat delimiter.
                    for (int i = 0; i < 5; ++i) h.add(UINT64_MAX);
                    h.add(remaining);
                }
                if (!fields.animal_effects.empty() || fields.animal->injury.recovered) {
                    // Distinct from the five-word grazing delimiter.
                    for (int i = 0; i < 6; ++i) h.add(UINT64_MAX);
                    h.add(fields.animal->injury.recovered);
                    hash_effects(fields.animal_effects);
                }
                if (const auto f = fields.animal_fractions; f.present()) {
                    for (int i = 0; i < 7; ++i) h.add(UINT64_MAX);
                    h.add(std::bit_cast<std::uint32_t>(f.remaining));
                    h.add(std::bit_cast<std::uint32_t>(f.previous));
                }
                if (fields.animal->chicken_data(e.kind)) {
                    for (int i = 0; i < 9; ++i) h.add(UINT64_MAX);
                    h.add(static_cast<std::uint8_t>(fields.animal->variant));
                    h.add(fields.animal->hatched);
                }
                if (fields.animal->farm_variant(e.kind)) {
                    for (int i = 0; i < 10; ++i) h.add(UINT64_MAX);
                    h.add(static_cast<std::uint8_t>(fields.animal->variant));
                }
                if (const auto impact = fields.animal->snow_contact) {
                    h.add(0x536e6f77486974ULL);
                    h.add(*impact);
                }
                if (const auto color = fields.animal->wool_color) {
                    for (int i = 0; i < 8; ++i) h.add(UINT64_MAX);
                    h.add(color);
                }
                if (fields.animal->has_feeding_data()) {
                    // Delimit the extension from the next entity ID or tick count.
                    h.add(UINT64_MAX);
                    h.add(static_cast<std::uint32_t>(fields.animal->forced_age));
                    h.add(fields.animal->love_cause.has_value());
                    if (const auto& cause = fields.animal->love_cause) {
                        h.add(cause->hi);
                        h.add(cause->lo);
                    }
                }
            }
        }
        h.add(l.ticks.size());
        for (const auto& t : l.ticks) {
            h.add(static_cast<std::uint64_t>(t.list)); h.add(t.tick.pos);
            h.add(static_cast<std::uint64_t>(t.tick.block) | (static_cast<std::uint64_t>(t.tick.registry_target) << 8));
            h.add(t.tick.due); h.add(static_cast<std::uint64_t>(t.tick.priority + 128)); h.add(t.tick.suborder);
        }
        h.add(l.block_events.size());
        for (const auto& e : l.block_events) { h.add(e.pos); h.add(static_cast<std::uint64_t>(e.block)); h.add(e.event); h.add(e.param); }
        h.add(l.turn_offs.size());
        for (const auto& [p, when] : l.turn_offs) { h.add(p); h.add(when); }
    }
    for (const auto& t : d.tickets) {
        h.add(t.id); h.add(static_cast<std::uint64_t>(t.dimension)); h.add(contracts::pack_chunk(t.center)); h.add(t.radius);
        h.add(static_cast<std::uint64_t>(t.type)); h.add(t.level); h.add(t.expires);
    }
    h.add(d.players.size());
    for (const auto& p : d.players) {
        if (const auto& m = p.merchant.read(); m.open()) {
            h.add(0x6d65726368616e74ULL);
            h.add(m.target.value);
            h.add(m.offer);
            h.add(static_cast<std::uint32_t>(m.standing));
            if (m.hero) { h.add(0x6865726fULL); h.add(m.hero); }
            for (const auto& slot : m.payment) {
                h.add(contracts::pack_stack(slot));
                h.add(slot.components.hash());
            }
        }
        if (!p.statistics.empty()) {
            h.add(0x7374617469737401ULL);
            h.add(p.statistics.size());
            for (unsigned i = 0; i < contracts::Statistics::groups; ++i) {
                for (const auto& [name, count] : p.statistics.group(static_cast<contracts::StatisticKind>(i))) {
                    h.add(i); h.add(name.size());
                    for (const unsigned char c : name) h.add(c);
                    h.add(static_cast<std::uint32_t>(count));
                }
            }
        }
        if (!p.knowledge.empty()) {
            h.add(0x6a6f75726e616c01ULL);
            h.add(p.knowledge.bytes().size());
            for (auto octet : p.knowledge.bytes()) h.add(std::to_integer<unsigned char>(octet));
        }
        if (const auto& profile = p.profile; !profile.empty()) {
            if (!profile.command_name.empty()) {
                h.add(UINT64_MAX); h.add(0x4e414d45); h.add(profile.command_name.size());
                for (unsigned char c : profile.command_name) h.add(c);
            }
            h.add(0x70726f66696c6501ULL);
            h.add(static_cast<std::uint32_t>(profile.score));
            h.add(profile.warning_ticks); h.add(profile.warning_cooldown); h.add(profile.warning_level);
            h.add(profile.flying); h.add(profile.entered_nether.has_value());
            if (profile.entered_nether) h.add(*profile.entered_nether);
            if (const auto& c = profile.contact; !c.empty()) {
                h.add(0x70726f66696c6502ULL);
                h.add(c.player.hi); h.add(c.player.lo); h.add(c.credit);
                h.add(c.attacker.high); h.add(c.attacker.low); h.add(static_cast<std::uint32_t>(c.elapsed));
            }
            h.add(profile.arrival() != nullptr);
            if (const auto* cold = profile.arrival()) {
                h.add(cold->velocity); h.add(static_cast<std::uint32_t>(cold->hurt_by));
                h.add(cold->hurt_time); h.add(cold->death_time);
            }
        }
        if (p.avatar) {
            const auto& a = *p.avatar;
            const auto& life = a.living;
            const auto real = [&](float value) { h.add(std::bit_cast<std::uint32_t>(value)); };
            h.add(0x6176617461720001ULL);
            h.add(static_cast<std::uint8_t>(a.dimension)); h.add(a.position);
            real(a.yaw); real(a.pitch); h.add(a.game_mode); h.add(a.held);
            h.add(a.on_ground); h.add(a.sprinting); h.add(contracts::double_bits(a.fall_distance));
            hash_locator(a.locator.read());
            hash_labels(a.labels);
            if (const auto& walk = a.footsteps; walk.active()) {
                h.add(0x464f4f5453544550ULL);
                h.add(static_cast<std::uint32_t>(walk.cell.x));
                h.add(static_cast<std::uint32_t>(walk.cell.y));
                h.add(static_cast<std::uint32_t>(walk.cell.z));
                h.add(walk.frost); h.add(walk.soul); h.add(walk.traction);
            }
            h.add(a.food); real(a.saturation); real(a.exhaustion); h.add(a.food_timer);
            if (a.loading) {
                h.add(0x4c6f6164696e6701ULL);
                h.add(a.loading);
            }
            if (a.vehicle.value) {
                h.add(0x426f617456656869ULL);
                h.add(a.vehicle.value);
            }
            if (a.stride.active()) {
                h.add(0x5374726964650001ULL);
                real(a.stride.distance); h.add(a.stride.next); h.add(a.stride.wet);
            }
            if (a.has_motion_data()) {
                h.add(0x5269707469646501ULL);
                h.add(contracts::double_bits(a.recent_motion.x));
                h.add(contracts::double_bits(a.recent_motion.y));
                h.add(contracts::double_bits(a.recent_motion.z));
                if (a.vertical_motion != 0) {
                    h.add(0x5269707469646503ULL);
                    h.add(contracts::double_bits(a.vertical_motion));
                }
                if (a.glide) {
                    const auto m = a.glide->motion;
                    h.add(0x476c696465000001ULL);
                    h.add(contracts::double_bits(m.x));
                    h.add(contracts::double_bits(m.y));
                    h.add(contracts::double_bits(m.z));
                    h.add(a.glide->wear_ticks);
                }
                h.add(a.spin_ticks);
                if (a.spin_ticks) {
                    h.add(a.spin_slot);
                    h.add(contracts::pack_stack(a.spin_weapon));
                    h.add(a.spin_weapon.components.hash());
                    if (const auto m = a.spin_motion; m != contracts::Vec3{}) {
                        h.add(0x5269707469646502ULL);
                        h.add(contracts::double_bits(m.x));
                        h.add(contracts::double_bits(m.y));
                        h.add(contracts::double_bits(m.z));
                    }
                }
            }
            if (a.has_travel_data()) {
                h.add(0x706f7274616c5001ULL);
                h.add(a.portal.charge); h.add(a.portal.cooldown);
                h.add(a.portal.nether_entry.has_value());
                if (a.portal.nether_entry) h.add(*a.portal.nether_entry);
                h.add(a.portal.end_entry); h.add(a.awaiting_credits); h.add(a.seen_credits);
                h.add(a.last_death.has_value());
                if (a.last_death) {
                    h.add(static_cast<std::uint8_t>(a.last_death->dimension));
                    h.add(a.last_death->position);
                }
                if (a.respawn) {
                    h.add(0x7265737061776e01ULL);
                    h.add(static_cast<std::uint8_t>(a.respawn->dimension));
                    h.add(a.respawn->position);
                    real(a.respawn->angle);
                    h.add(a.respawn->forced);
                }
                if (a.has_sleep_data()) {
                    h.add(0x736c656570000001ULL);
                    h.add(a.sleep_timer);
                    h.add(a.sleeping_at.has_value());
                    if (a.sleeping_at) h.add(*a.sleeping_at);
                }
            }
            real(life.health); real(life.absorption); h.add(life.fire_ticks); h.add(life.air); h.add(life.frozen_ticks);
            h.add(life.hurt_cooldown); real(life.last_hurt); h.add(life.ticks_alive); h.add(life.dead);
            hash_effects(life.effects);
            if (life.keeps_attributes()) {
                h.add(0x776f726e61747472ULL);
                hash_attributes(life.attributes);
                h.add(life.worn.size());
                for (const auto& worn : life.worn) {
                    h.add(std::to_underlying(worn.slot)); h.add(std::to_underlying(worn.attribute)); h.add(worn.silent);
                    hash_id(worn.modifier.id);
                    h.add(std::bit_cast<std::uint64_t>(worn.modifier.amount));
                    h.add(std::to_underlying(worn.modifier.operation));
                }
            }
        }
        if (!p.shoulders.empty()) {
            WorldDump attachment;
            auto& level = attachment.levels.emplace_back();
            level.dimension = p.avatar->dimension;
            level.entities = p.shoulders;
            h.add(0x53686f756c646572ULL);
            h.add(p.shoulder_mask); h.add(p.shoulder_delay); h.add(p.shoulder_release);
            h.add(digest(attachment));
        }
        if (!p.saved_boat.empty()) {
            // Reuse the canonical entity digest in a player-free subrecord.
            WorldDump attachment;
            auto& level = attachment.levels.emplace_back();
            level.dimension = p.avatar->dimension;
            level.entities = p.saved_boat;
            h.add(0x526f6f7456656801ULL);
            h.add(digest(attachment));
        }
        if (!p.pearls.empty()) {
            h.add(0x506561726c730001ULL);
            h.add(p.pearls.size());
            for (const auto& pearl : p.pearls) {
                h.add(static_cast<std::uint8_t>(pearl.dimension));
                h.add(pearl.uuid.high); h.add(pearl.uuid.low);
                h.add(pearl.position); h.add(pearl.velocity); h.add(pearl.own_random);
                h.add(std::bit_cast<std::uint32_t>(pearl.yaw)); h.add(std::bit_cast<std::uint32_t>(pearl.pitch));
                h.add(pearl.left_owner);
                h.add(contracts::pack_stack(pearl.projectile)); h.add(pearl.projectile.components.hash());
            }
        }
        h.add(p.player.hi); h.add(p.player.lo); h.add(contracts::pack_stack(p.cursor)); h.add(p.cursor.components.hash());
        for (const auto& s : p.slots) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        if (p.has_extra_equipment()) {
            h.add(0x4578747261457101ULL);
            for (const auto& s : p.extra_equipment) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        }
        for (const auto& s : p.table) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        h.add(static_cast<std::uint32_t>(p.table_recipe));
        for (const auto& s : p.cutter) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        h.add(static_cast<std::uint16_t>(p.cutter_recipe));
        for (const auto& s : p.smith) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        for (const auto& s : p.grind) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        for (const auto& s : p.loom) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        h.add(static_cast<std::uint16_t>(p.loom_pattern));
        for (const auto& s : p.anvil) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        h.add(p.anvil_name.size());
        for (const char ch : p.anvil_name) h.add(static_cast<std::uint8_t>(ch));
        h.add(static_cast<std::uint32_t>(p.anvil_cost));
        for (const auto& s : p.enchant) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        for (std::size_t i = 0; i < 3; ++i) {
            h.add(static_cast<std::uint32_t>(p.enchant_costs[i]));
            h.add(static_cast<std::uint32_t>(p.enchant_clues[i]));
            h.add(static_cast<std::uint32_t>(p.enchant_clue_levels[i]));
        }
        h.add(static_cast<std::uint32_t>(p.xp_seed));
        h.add(p.viewing.has_value());
        if (p.viewing) h.add(*p.viewing);
        for (const auto& s : p.ender) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        for (const auto& s : p.beacon) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        h.add(static_cast<std::uint32_t>(p.xp_level)); h.add(std::bit_cast<std::uint32_t>(p.xp_progress));
        h.add(static_cast<std::uint32_t>(p.xp_total)); h.add(p.xp_ready);
        h.add(p.drag_stage); h.add(p.drag_type); h.add(p.drag_slots.size());
        for (const auto slot : p.drag_slots) h.add(static_cast<std::uint16_t>(slot));
    }
    h.add(static_cast<std::uint32_t>(d.last_map_id));
    h.add(d.maps.size());
    for (const auto& m : d.maps) {
        h.add(static_cast<std::uint32_t>(m.id));
        h.add(static_cast<std::uint32_t>(m.x_center)); h.add(static_cast<std::uint32_t>(m.z_center));
        h.add(m.scale); h.add(static_cast<std::uint64_t>(m.dimension));
        h.add(static_cast<std::uint64_t>(m.locked) | static_cast<std::uint64_t>(m.tracking_position) << 1 | static_cast<std::uint64_t>(m.unlimited_tracking) << 2);
        for (std::size_t k = 0; k < m.colors.size(); k += 8) {
            std::uint64_t word{};
            for (std::size_t b = 0; b < 8 && k + b < m.colors.size(); ++b) word |= static_cast<std::uint64_t>(m.colors[k + b]) << (8 * b);
            h.add(word);
        }
        h.add(m.holders.size());
        for (const auto& holder : m.holders) { h.add(holder.player.hi); h.add(holder.player.lo); h.add(holder.step); }
        if (!m.banners.empty() || !m.frames.empty()) {
            h.add(0x4d41504d41524b53ULL);
            const auto position = [&](contracts::BlockPos p) {
                h.add(static_cast<std::uint32_t>(p.x));
                h.add(static_cast<std::uint32_t>(p.y));
                h.add(static_cast<std::uint32_t>(p.z));
            };
            h.add(m.banners.size());
            for (const auto& b : m.banners) {
                position(b.pos); h.add(b.dye); h.add(b.label.hash()); h.add(b.facing);
            }
            h.add(m.frames.size());
            for (const auto& f : m.frames) {
                position(f.pos); h.add(static_cast<std::uint32_t>(f.angle)); h.add(static_cast<std::uint32_t>(f.entity)); h.add(f.facing);
            }
        }
    }
    if (!d.scores.empty()) {
        const auto& scores = d.scores.image();
        const auto text = [&](std::string_view s) {
            h.add(s.size());
            for (unsigned char c : s) h.add(c);
        };
        if (!scores.teams.empty()) {
            h.add(0x5465616d73000001ULL);
            h.add(scores.teams.size());
            for (const auto& [name, team] : scores.teams) {
                text(name);
                for (const auto* value : {&team.display, &team.prefix, &team.suffix}) {
                    text(value->text);
                    text(value->color);
                    h.add(value->present);
                    h.add(value->enabled);
                }
                h.add(team.color);
                h.add(team.visibility);
                h.add(team.deaths);
                h.add(team.collision);
                h.add(team.friendly_fire);
                h.add(team.see_invisible);
                h.add(team.members.size());
                for (const auto& member : team.members) text(member);
            }
        }
        if (scores.extended()) {
            h.add(0x53636f72654d0001ULL);
            const auto label = [&](const contracts::BossTitle& v) {
                text(v.text);
                text(v.color);
                h.add(v.present);
                h.add(v.enabled);
            };
            const auto format = [&](const contracts::ScoreFormat& value) {
                h.add(static_cast<std::uint8_t>(value.kind));
                label(value.value);
            };
            h.add(scores.objectives.size());
            for (const auto& objective : scores.objectives) {
                const auto& settings = objective.settings;
                text(settings.criterion);
                label(settings.style);
                h.add(settings.automatic);
                format(settings.format);
                h.add(settings.rows.size());
                for (const auto& [name, row] : settings.rows) {
                    text(name);
                    h.add(row.enabled);
                    h.add(row.display.has_value());
                    if (row.display) label(*row.display);
                    format(row.format);
                    h.add(row.profile.hi);
                    h.add(row.profile.lo);
                }
            }
        }
        h.add(scores.objectives.size());
        for (const auto& objective : scores.objectives) {
            text(objective.name);
            text(objective.display);
            h.add(objective.hearts);
        }
        h.add(scores.slots.size());
        for (const auto& [slot, id] : scores.slots) { h.add(slot); h.add(id); }
        h.add(scores.capacity);
        h.add(scores.holders.size());
        for (const auto& row : scores.holders) {
            h.add(row.position);
            text(row.holder);
            h.add(row.scores.size());
            for (const auto& [id, value] : row.scores) {
                h.add(id);
                h.add(static_cast<std::uint32_t>(value));
            }
        }
    }
    if (!d.templates.empty()) {
        h.add(0x54656d706c617465ULL);
        h.add(d.templates.entries().size());
        for (const auto& [id, value] : d.templates.entries()) {
            h.add(id.size());
            for (unsigned char c : id) h.add(c);
            h.add(value.hash);
        }
    }
    if (!d.command_storage.empty()) {
        h.add(0x436d6453746f7265ULL);
        h.add(d.command_storage.image().size());
        for (const auto& [id, value] : d.command_storage.image()) {
            h.add(id.size());
            for (unsigned char c : id) h.add(c);
            h.add(value.bytes().size());
            for (auto byte : value.bytes()) h.add(std::to_integer<std::uint8_t>(byte));
        }
    }
    if (!d.bossbars.empty()) {
        const auto& entries = d.bossbars.image().entries;
        const auto text = [&](std::string_view s) {
            h.add(s.size());
            for (unsigned char c : s) h.add(c);
        };
        h.add(0x426f737342617273ULL);
        h.add(entries.size());
        for (const auto& [id, bar] : entries) {
            text(id);
            text(bar.name.text);
            text(bar.name.color);
            h.add(bar.name.present);
            h.add(bar.name.enabled);
            h.add(static_cast<std::uint32_t>(bar.value));
            h.add(static_cast<std::uint32_t>(bar.maximum));
            h.add(static_cast<std::uint8_t>(bar.color));
            h.add(static_cast<std::uint8_t>(bar.overlay));
            h.add(bar.visible);
            h.add(bar.darken_screen);
            h.add(bar.play_music);
            h.add(bar.create_fog);
            h.add(bar.players.size());
            for (const auto player : bar.players) { h.add(player.hi); h.add(player.lo); }
        }
        if (const auto& order = d.bossbars.image().order) {
            h.add(0x426f73734f726472ULL);
            h.add(order->bucket_bits);
            h.add(order->ranks.size());
            for (auto rank : order->ranks) h.add(rank);
        }
    }
    return h.value();
}

struct Entity::Extra {
    // Older readers accepted a logically empty stack with extra
    // metadata and negative zero in inactive motion fields.
    struct Retained {
        ItemStack stack;
        double last_dy;
        float yaw;
        std::optional<contracts::PlayerKey> recipient{};
        EntityTags tags{};
        contracts::ComponentPatch arrow_data{};
        double arrow_damage{2.0};
        std::optional<entity::Uuid> thrower{};
    };
    using Effects = std::vector<effects::Effect>;
    struct Animal {
        Effects effects;
        AnimalFractions fractions;
        AnimalAttacker attacker;
        AnimalEffectProfile profile;
        AnimalTraits traits;
        AnimalName display;
        std::optional<GroundRoam> roam;
        bool operator==(const Animal&) const = default;
    };
    // The shared creature record, or an empty one.
    static const Animal& creature(const Entity& e) noexcept {
        static const Animal none;
        const auto* data = e.extra_ ? std::get_if<Animal>(&e.extra_->value) : nullptr;
        return data ? *data : none;
    }
    std::variant<Retained, Animal> value;
    std::optional<Leash> leash{};
    contracts::SavedAttributes attributes{};
    // Livestock counts its wounds down from the limit of the kind. Health
    // beyond it, which only an attribute allows, stands here.
    float raised_health{};
    // Whether the record would be missed if it were dropped.
    [[nodiscard]] bool idle() const {
        const auto* data = std::get_if<Animal>(&value);
        return data && *data == Animal{} && !leash && attributes.empty() && !raised_health;
    }
};

const Leash* Entity::leash() const noexcept {
    return extra_ && extra_->leash ? &*extra_->leash : nullptr;
}

bool Entity::set_leash(std::optional<Leash> value) {
    if (value && (!matches_kind() || !leash_body() || !value->valid() ||
                  (uuid != entity::Uuid{} && value->holder == uuid))) return false;
    if (!value && !leash()) return true;
    if (value && leash() && *leash() == *value) return true;
    auto next = extra_ ? std::make_shared<Extra>(*extra_) : std::make_shared<Extra>(Extra::Animal{});
    next->leash = value;
    if (next->idle()) extra_.reset();
    else extra_ = std::move(next);
    return true;
}

const contracts::SavedAttributes& Entity::saved_attributes() const noexcept {
    static const contracts::SavedAttributes none;
    return extra_ ? extra_->attributes : none;
}

bool Entity::set_saved_attributes(contracts::SavedAttributes value) {
    if (!value.empty() && (!matches_kind() || !living_body())) return false;
    if (value == saved_attributes()) return true;
    auto next = extra_ ? std::make_shared<Extra>(*extra_) : std::make_shared<Extra>(Extra::Animal{});
    next->attributes = std::move(value);
    // Health that only the earlier list allowed falls to the new limit.
    if (!saved_attributes().empty() && matches_kind()) {
        const auto own = own_health();
        const auto most = std::max(own, static_cast<float>(next->attributes.value(contracts::AttributeKey::max_health, own)));
        if (next->raised_health > most) next->raised_health = most > own ? most : 0.f;
        auto* hp = undead_family() ? &undead().health : has_ground_body() ? &hostile_mob().health :
                   fish_family() ? &fish().health : kind == EntityKind::endermite ? &endermite().health : nullptr;
        if (hp && *hp > most && *hp <= maximum_health()) *hp = most;
    }
    if (next->idle()) extra_.reset();
    else extra_ = std::move(next);
    return true;
}

float Entity::raised_health() const noexcept { return extra_ ? extra_->raised_health : 0.f; }

bool Entity::valid_raised_health(float hp) const noexcept {
    if (hp == 0.f) return !std::signbit(hp);
    return matches_kind() && animal_species(kind) && hp > own_health() && hp <= maximum_health() &&
           !animal().injury.damage && !animal().injury.death_time && !animal_fractions().remaining;
}

bool Entity::set_raised_health(float hp) {
    if (!valid_raised_health(hp)) return false;
    if (hp == raised_health()) return true;
    auto next = std::make_shared<Extra>(*extra_);
    next->raised_health = hp;
    if (next->idle()) extra_.reset();
    else extra_ = std::move(next);
    return true;
}

float Entity::own_health() const noexcept {
    if (undead_family()) return contracts::skeleton_max_health(skeleton_species(kind));
    if (ground_mob_profile(kind)) return ground_body(*this).health;
    if (fish_family()) return 3.f;
    if (kind == EntityKind::endermite) return 8.f;
    return static_cast<float>(AnimalInjury::maximum(kind));
}

float Entity::maximum_health() const noexcept {
    return static_cast<float>(attribute(contracts::AttributeKey::max_health, own_health()));
}

std::optional<contracts::PlayerKey> Entity::item_owner() const noexcept {
    if (kind != EntityKind::item || !extra_) return {};
    const auto* kept = std::get_if<Extra::Retained>(&extra_->value);
    return kept ? kept->recipient : std::nullopt;
}

bool Entity::set_item_owner(std::optional<contracts::PlayerKey> recipient) {
    if (kind != EntityKind::item || !matches_kind() || recipient == contracts::PlayerKey{}) return false;
    if (recipient == item_owner()) return true;
    const auto dy = saved_last_dy();
    const auto yaw = saved_yaw();
    const auto source = item_thrower();
    if (recipient || source || std::signbit(dy) || std::signbit(yaw))
        extra_ = std::make_shared<Extra>(Extra::Retained{{}, dy, yaw, recipient, {}, {}, 2.0, source});
    else extra_.reset();
    return true;
}

std::optional<entity::Uuid> Entity::item_thrower() const noexcept {
    if (kind != EntityKind::item || !extra_) return {};
    const auto* kept = std::get_if<Extra::Retained>(&extra_->value);
    return kept ? kept->thrower : std::nullopt;
}

bool Entity::set_item_thrower(std::optional<entity::Uuid> source) {
    if (kind != EntityKind::item || !matches_kind() || source == entity::Uuid{}) return false;
    if (source == item_thrower()) return true;
    const auto dy = saved_last_dy();
    const auto yaw = saved_yaw();
    const auto recipient = item_owner();
    if (source || recipient || std::signbit(dy) || std::signbit(yaw))
        extra_ = std::make_shared<Extra>(Extra::Retained{{}, dy, yaw, recipient, {}, {}, 2.0, source});
    else extra_.reset();
    return true;
}

namespace {
// Fractional hits need nonzero source and injury fields. Keep live
// animals strictly below the death sentinel even for very small HP.
std::uint8_t injury_code(float maximum, float hp) noexcept {
    if (hp == maximum) return 0;
    return static_cast<std::uint8_t>(std::max(1.f, maximum - std::ceil(hp)));
}
std::uint8_t impact_code(float hit) noexcept {
    if (!hit) return 0;
    return static_cast<std::uint8_t>(std::max(1.f, std::floor(hit)));
}
bool bounded(float n, float limit) noexcept {
    return n >= 0 && n <= limit && !std::signbit(n);
}
} // namespace

bool AnimalFractions::valid(EntityKind kind, AnimalInjury injury) const noexcept {
    if (!present()) return true;
    const float limit = static_cast<float>(AnimalInjury::maximum(kind));
    if (!limit || !bounded(remaining, limit) || !bounded(previous, limit)) return false;
    if (remaining && (remaining == std::floor(remaining) || injury_code(limit, remaining) != injury.damage ||
                      (!injury.landed && !injury.arrow_damage))) return false;
    if (previous && (previous == std::floor(previous) || impact_code(previous) != injury.arrow_damage)) return false;
    return true;
}

const std::vector<effects::Effect>& Entity::animal_effects() const noexcept {
    static const Extra::Effects empty;
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->effects : empty;
}

bool AnimalEffectProfile::has_speed(std::span<const effects::Effect> list) const noexcept {
    for (const auto& effect : list)
        if (attribute(effect.id) & (speed | slowness) & ~detached) return true;
    return false;
}

bool AnimalEffectProfile::valid(std::span<const effects::Effect> list) const noexcept {
    std::uint8_t available{};
    for (const auto& effect : list) {
        if (expired_poison && effect.id == 18) return false;
        available |= attribute(effect.id);
    }
    if ((detached & ~available) || (speed_base && (!detached || has_speed(list)))) return false;
    return !expired_poison || (!expired_poison->duration && expired_poison->amplifier >= 0 &&
                               expired_poison->amplifier <= 255);
}

void AnimalEffectProfile::reconcile(std::span<const effects::Effect> before,
                                    std::span<const effects::Effect> after) noexcept {
    if (!present()) return;
    std::uint8_t keep{};
    for (const auto& effect : after) {
        if (effect.id == 18) expired_poison.reset();
        const auto bit = attribute(effect.id);
        if (!(bit & detached)) continue;
        const auto prior = std::ranges::find(before, effect.id, &effects::Effect::id);
        if (prior == before.end()) continue;
        auto old = prior->levels.front();
        const auto& next = effect.levels.front();
        if (old.duration > 0 && old.duration - 1 == next.duration) --old.duration;
        if (old == next) keep |= bit;
    }
    detached = keep;
    if (!detached || has_speed(after)) speed_base = false;
}

void Entity::install_animal_extra(AnimalFractions fractions, std::vector<effects::Effect> list,
                                  AnimalAttacker attacker, AnimalEffectProfile profile, AnimalTraits traits,
                                  const AnimalName& display, std::optional<GroundRoam> roam) {
    if (list.empty() && !fractions.present() && !attacker.present() && !profile.present() && !traits.present() &&
        !display.present() && !roam && !leash() && saved_attributes().empty() && !raised_health())
        extra_.reset();
    else extra_ = std::make_shared<Extra>(Extra::Animal{std::move(list), fractions, attacker, profile, traits, display, roam},
                                          extra_ ? extra_->leash : std::nullopt, saved_attributes(), raised_health());
}

std::optional<GroundRoam> Entity::ground_roam() const noexcept {
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->roam : std::nullopt;
}

namespace {
// The data of one of them can change while it is at a door.
constexpr bool door_breaking_kind(EntityKind kind) noexcept {
    return kind == EntityKind::zombie || kind == EntityKind::husk;
}
} // namespace
bool Entity::breaks_doors() const noexcept { return door_breaking_kind(kind) && zombie().can_break_doors; }

bool Entity::set_ground_roam(std::optional<GroundRoam> route) {
    if (!matches_kind() || !ground_hunter() || (route && (!route->valid(tick_count) || (route->at_door() && !door_breaking_kind(kind)))))
        return false;
    if (route != ground_roam())
        install_animal_extra(animal_fractions(), animal_effects(), animal_attacker(), animal_effect_profile(),
                             animal_traits(), animal_display(), route);
    return true;
}

bool AnimalName::valid_text(const contracts::ComponentPatch& patch) {
    if (patch.empty()) return true;
    if ((patch.protocol() != 769 && patch.protocol() != 772) ||
        patch.added().size() != 1 || patch.added().front().type != custom_name || !patch.removed().empty() ||
        patch.typed() != contracts::ComponentPatch::Typed{} || patch.value_bytes() > (1U << 20)) return false;
    using namespace protocol::nbt;
    const auto& bytes = patch.added().front().value;
    protocol::Reader in(bytes);
    const auto root = read_network(in, {.reject_duplicate_keys = true});
    if (!root || in.remaining()) return false;
    if (root->type() == TagType::string) return true;
    if (root->type() != TagType::compound && root->type() != TagType::list) return false;
    return root->type() == TagType::compound ? !root->keys().empty() : !root->items().empty();
}

const AnimalName& Entity::animal_display() const noexcept {
    static const AnimalName unnamed;
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->display : unnamed;
}

bool Entity::set_animal_name(contracts::ComponentPatch name, bool visible, bool persistent) {
    if (!matches_kind() || (!animal_species(kind) && kind != EntityKind::endermite &&
                           !undead_family() && !has_ground_body() && !fish_family()) ||
        (persistent && (name.empty() || fish_family() || has_ground_body() ||
                        undead_family() || (animal_species(kind) && !animal_traits().persistent))) ||
        !AnimalName::valid_text(name)) return false;
    AnimalName display{std::move(name), visible, persistent};
    if (display != animal_display()) {
        install_animal_extra(animal_fractions(), animal_effects(), animal_attacker(), animal_effect_profile(),
                             animal_traits(), display, ground_roam());
    }
    return true;
}

bool Entity::supports_animal_name(const contracts::VersionBundle& bundle) const noexcept {
    const auto& display = animal_display();
    return !display.present() || (bundle.rules && bundle.rules->id == contracts::portal_rules &&
        (bundle.protocol == 769 || bundle.protocol == 772) &&
        (display.text.empty() || display.text.protocol() == bundle.protocol));
}

EndermiteTraits Entity::endermite_traits() const noexcept {
    return kind == EntityKind::endermite && matches_kind() ? endermite().traits : EndermiteTraits{};
}

bool Entity::set_endermite_traits(EndermiteTraits traits) {
    if (kind != EntityKind::endermite || !matches_kind() || !endermite().valid_traits(traits)) return false;
    endermite().traits = traits;
    return true;
}

AnimalTraits Entity::animal_traits() const noexcept {
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->traits : AnimalTraits{};
}

bool Entity::valid_animal_traits(const AnimalTraits& traits) const noexcept {
    if (!matches_kind() || !animal_species(kind) || !traits.valid()) return false;
    if (!traits.persistent && animal_display().persistent) return false;
    if (!traits.present()) return true;
    const auto& body = animal();
    using enum animal::BreedOrigin;
    if (!traits.mobile)
        return body.timers.no_ai && body.activity.origin == stationary && (body.no_gravity || traits.held_motion);
    if (body.hatched || body.no_gravity != traits.floating || body.timers.no_ai) return false;
    if (body.activity.walking() && traits.angles() &&
        body.activity.yaw_bits() != std::bit_cast<std::uint32_t>(traits.steering_yaw())) return false;
    switch (body.activity.origin) {
    case born: return true;
    // A passage out of the overworld turns these into the egg origins.
    case mobile: case walking_born: case egg_cow: return kind == EntityKind::cow;
    case walking_flock: case flock_born: case egg_flock: return kind != EntityKind::cow;
    default: return false;
    }
}

bool Entity::set_animal_traits(AnimalTraits traits) {
    if (!valid_animal_traits(traits)) return false;
    if (traits != animal_traits()) {
        install_animal_extra(animal_fractions(), animal_effects(), animal_attacker(), animal_effect_profile(), traits, animal_display(), ground_roam());
    }
    return true;
}

bool Entity::supports_animal_traits(const contracts::VersionBundle& bundle) const noexcept {
    const auto traits = animal_traits();
    return !traits.present() || (bundle.rules && bundle.rules->id == contracts::portal_rules &&
        (bundle.protocol == 769 || bundle.protocol == 772) && valid_animal_traits(traits));
}

AnimalEffectProfile Entity::animal_effect_profile() const noexcept {
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->profile : AnimalEffectProfile{};
}

bool Entity::valid_animal_effect_profile(const AnimalEffectProfile& profile) const noexcept {
    const bool mite = kind == EntityKind::endermite;
    if (!matches_kind() || (!mite && !animal_species(kind))) return false;
    if (profile.frozen() && (mite || !animal().timers.no_ai || !animal().no_gravity ||
                             !profile.valid(animal_effects()) || (profile.expired_poison && tick_count))) return false;
    if (!profile.high_hit) return !std::signbit(profile.high_hit);
    const auto limit = mite ? 8.f : static_cast<float>(AnimalInjury::maximum(kind));
    if (!(profile.high_hit > limit && profile.high_hit <= AnimalEffectProfile::maximum_hit)) return false;
    if (mite) return endermite().health && endermite().hurt_time && endermite().activity.last_hit == limit;
    return animal_health() && animal().injury.hurt_time && animal_last_hit() == limit;
}

bool Entity::set_animal_effect_profile(AnimalEffectProfile profile) {
    if (!valid_animal_effect_profile(profile)) return false;
    if (profile == animal_effect_profile()) return true;
    install_animal_extra(animal_fractions(), animal_effects(), animal_attacker(), profile, animal_traits(), animal_display(), ground_roam());
    return true;
}

bool Entity::supports_animal_effect_profile(const contracts::VersionBundle& bundle) const noexcept {
    const auto profile = animal_effect_profile();
    if (!profile.present()) return true;
    return bundle.rules && bundle.rules->id == contracts::portal_rules &&
           (bundle.protocol == 772 || (bundle.protocol == 769 && !(profile.detached & AnimalEffectProfile::invisible)));
}

bool AnimalAttacker::valid(std::uint32_t tick, std::uint8_t credit, bool dead) const noexcept {
    if (!present()) return true; // A legacy credit has no stored source.
    if (live_769 && (!mob || loading || (player && player_stamp != mob_stamp))) return false;
    if ((owner != contracts::PlayerKey{}) != (player || mob)) return false;
    if (!player && player_stamp) return false;
    if (player && player_age(tick) > player_credit_ticks) return false;
    if (credit != (dead ? 0 : remaining(tick))) return false;
    if (mob && (elapsed(tick) < -player_credit_ticks || elapsed(tick) > player_credit_ticks)) return false;
    if (loading) {
        if (tick || (!mob_stamp && !previous_stamp) || (!mob && mob_stamp)) return false;
    } else if (previous_stamp) return false;
    return true;
}

AnimalAttacker Entity::animal_attacker() const noexcept {
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->attacker : AnimalAttacker{};
}

namespace {
bool valid_attacker(const Entity& e, const AnimalAttacker& value) {
    const auto check = [&](const auto& mob) {
        return value.valid(e.tick_count, mob.player_credit, !mob.health);
    };
    if (e.undead_family()) return check(e.undead());
    if (e.has_ground_body()) return check(e.hostile_mob());
    if (e.kind == EntityKind::endermite) return check(e.endermite());
    if (e.fish_family()) return check(e.fish());
    return animal_species(e.kind) && value.valid(e.tick_count, e.animal().player_credit, e.animal().injury.dead(e.kind));
}
} // namespace

bool Entity::set_animal_attacker(AnimalAttacker value) {
    if (!matches_kind() || !valid_attacker(*this, value)) return false;
    if (value == animal_attacker()) return true;
    install_animal_extra(animal_fractions(), animal_effects(), value, animal_effect_profile(), animal_traits(), animal_display(), ground_roam());
    return true;
}

bool Entity::supports_animal_attacker(const contracts::VersionBundle& bundle) const noexcept {
    const auto source = animal_attacker();
    if (!source.present()) return true;
    if (!matches_kind() || (!animal_species(kind) && kind != EntityKind::endermite &&
                            !has_ground_body() && !fish_family() && !undead_family()) ||
        !bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
    if (source.live_769) return bundle.protocol == 769;
    return bundle.protocol == 772 || (bundle.protocol == 769 && !source.loading && !source.player && !source.mob);
}

AnimalFractions Entity::animal_fractions() const noexcept {
    const auto* data = extra_ ? std::get_if<Extra::Animal>(&extra_->value) : nullptr;
    return data ? data->fractions : AnimalFractions{};
}

float Entity::animal_health() const noexcept {
    if (!animal_species(kind) || !matches_kind()) return 0;
    if (const auto hp = raised_health()) return hp;
    if (const auto hp = animal_fractions().remaining) return hp;
    return static_cast<float>(AnimalInjury::maximum(kind)) - animal().injury.damage;
}

float Entity::animal_last_hit() const noexcept {
    if (!animal_species(kind) || !matches_kind()) return 0;
    if (const auto prior = animal_fractions().previous) return prior;
    return static_cast<float>(animal().injury.arrow_damage);
}

void Entity::keep_animal_extra(AnimalFractions fractions, std::vector<effects::Effect> list) {
    const auto attacker = animal_attacker();
    auto profile = animal_effect_profile();
    profile.reconcile(animal_effects(), list);
    install_animal_extra(fractions, std::move(list), attacker, profile, animal_traits(), animal_display(), ground_roam());
}

bool Entity::set_animal_effects(std::vector<effects::Effect> list) {
    if (!matches_kind() || !animal_species(kind) || !living::valid_effects(list) ||
        (!list.empty() && !animal().injury.active())) return false;
    keep_animal_extra(animal_fractions(), std::move(list));
    return true;
}

bool Entity::set_splash_effects(std::vector<effects::Effect> list) {
    if (!matches_kind() || (!animal_species(kind) && kind != EntityKind::endermite &&
                           !undead_family() && !has_ground_body() && !fish_family()) ||
        !living::valid_effects(list)) return false;
    const auto fractions = animal_species(kind) && animal().injury.active() ? animal_fractions() : AnimalFractions{};
    keep_animal_extra(fractions, std::move(list));
    return true;
}

bool Entity::set_animal_health(float hp, float last) {
    if (!animal_species(kind) || !matches_kind()) return false;
    const float limit = static_cast<float>(AnimalInjury::maximum(kind));
    const auto raised = hp > limit && hp <= maximum_health() ? hp : 0.f;
    if (raised) hp = limit;
    if (!bounded(hp, limit) || !bounded(last, limit)) return false;
    auto wound = animal().injury;
    wound.damage = injury_code(limit, hp);
    wound.arrow_damage = impact_code(last);
    wound.recovered = wound.healing_required();
    AnimalFractions f{hp == std::floor(hp) ? 0.f : hp, last == std::floor(last) ? 0.f : last};
    if (!f.valid(kind, wound) || (last && wound.landed)) return false;
    if (raised_health() && !set_raised_health(0.f)) return false;
    if (f != animal_fractions()) keep_animal_extra(f, animal_effects());
    animal().injury = wound;
    return !raised || set_raised_health(raised);
}

bool Entity::set_animal_extra(AnimalFractions f, std::vector<effects::Effect> list) {
    if (!matches_kind() || !animal_species(kind) || !f.valid(kind, animal().injury) ||
        !living::valid_effects(list) || (!list.empty() && !animal().injury.active())) return false;
    keep_animal_extra(f, std::move(list));
    return true;
}

namespace {
constexpr std::size_t slot(EntityKind kind) { return static_cast<std::size_t>(kind) - 1; }

auto& fireball_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::wind_charge: return contracts::get<slot(EntityKind::wind_charge)>(payload);
    case EntityKind::breeze_wind_charge: return contracts::get<slot(EntityKind::breeze_wind_charge)>(payload);
    case EntityKind::llama_spit: return contracts::get<slot(EntityKind::llama_spit)>(payload);
    case EntityKind::wither_skull: return contracts::get<slot(EntityKind::wither_skull)>(payload);
    case EntityKind::shulker_bullet: return contracts::get<slot(EntityKind::shulker_bullet)>(payload);
    case EntityKind::dragon_fireball: return contracts::get<slot(EntityKind::dragon_fireball)>(payload);
    case EntityKind::small_fireball: return contracts::get<slot(EntityKind::small_fireball)>(payload);
    case EntityKind::fireball: return contracts::get<slot(EntityKind::fireball)>(payload);
    default: throw std::bad_variant_access{};
    }
}

auto& ground_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::silverfish: return contracts::get<slot(EntityKind::silverfish)>(payload);
    case EntityKind::iron_golem: return contracts::get<slot(EntityKind::iron_golem)>(payload);
    case EntityKind::slime: return contracts::get<slot(EntityKind::slime)>(payload);
    case EntityKind::magma_cube: return contracts::get<slot(EntityKind::magma_cube)>(payload);
    case EntityKind::enderman: return contracts::get<slot(EntityKind::enderman)>(payload);
    case EntityKind::blaze: return contracts::get<slot(EntityKind::blaze)>(payload);
    case EntityKind::ghast: return contracts::get<slot(EntityKind::ghast)>(payload);
    case EntityKind::cat: return contracts::get<slot(EntityKind::cat)>(payload);
    case EntityKind::horse: return contracts::get<slot(EntityKind::horse)>(payload);
    case EntityKind::armor_stand: return contracts::get<slot(EntityKind::armor_stand)>(payload);
    case EntityKind::camel: return contracts::get<slot(EntityKind::camel)>(payload);
    case EntityKind::allay: return contracts::get<slot(EntityKind::allay)>(payload);
    case EntityKind::hoglin: return contracts::get<slot(EntityKind::hoglin)>(payload);
    case EntityKind::piglin: return contracts::get<slot(EntityKind::piglin)>(payload);
    case EntityKind::piglin_brute: return contracts::get<slot(EntityKind::piglin_brute)>(payload);
    case EntityKind::zoglin: return contracts::get<slot(EntityKind::zoglin)>(payload);
    case EntityKind::strider: return contracts::get<slot(EntityKind::strider)>(payload);
    case EntityKind::donkey: return contracts::get<slot(EntityKind::donkey)>(payload);
    case EntityKind::mule: return contracts::get<slot(EntityKind::mule)>(payload);
    case EntityKind::skeleton_horse: return contracts::get<slot(EntityKind::skeleton_horse)>(payload);
    case EntityKind::zombie_horse: return contracts::get<slot(EntityKind::zombie_horse)>(payload);
    case EntityKind::llama: return contracts::get<slot(EntityKind::llama)>(payload);
    case EntityKind::trader_llama: return contracts::get<slot(EntityKind::trader_llama)>(payload);
    case EntityKind::happy_ghast: return contracts::get<slot(EntityKind::happy_ghast)>(payload);
    case EntityKind::giant: return contracts::get<slot(EntityKind::giant)>(payload);
    case EntityKind::creaking: return contracts::get<slot(EntityKind::creaking)>(payload);
    case EntityKind::bat: return contracts::get<slot(EntityKind::bat)>(payload);
    case EntityKind::parrot: return contracts::get<slot(EntityKind::parrot)>(payload);
    case EntityKind::wolf: return contracts::get<slot(EntityKind::wolf)>(payload);
    case EntityKind::ocelot: return contracts::get<slot(EntityKind::ocelot)>(payload);
    case EntityKind::turtle: return contracts::get<slot(EntityKind::turtle)>(payload);
    case EntityKind::squid: return contracts::get<slot(EntityKind::squid)>(payload);
    case EntityKind::glow_squid: return contracts::get<slot(EntityKind::glow_squid)>(payload);
    case EntityKind::dolphin: return contracts::get<slot(EntityKind::dolphin)>(payload);
    case EntityKind::axolotl: return contracts::get<slot(EntityKind::axolotl)>(payload);
    case EntityKind::frog: return contracts::get<slot(EntityKind::frog)>(payload);
    case EntityKind::tadpole: return contracts::get<slot(EntityKind::tadpole)>(payload);
    case EntityKind::bee: return contracts::get<slot(EntityKind::bee)>(payload);
    case EntityKind::armadillo: return contracts::get<slot(EntityKind::armadillo)>(payload);
    case EntityKind::goat: return contracts::get<slot(EntityKind::goat)>(payload);
    case EntityKind::panda: return contracts::get<slot(EntityKind::panda)>(payload);
    case EntityKind::fox: return contracts::get<slot(EntityKind::fox)>(payload);
    case EntityKind::rabbit: return contracts::get<slot(EntityKind::rabbit)>(payload);
    case EntityKind::polar_bear: return contracts::get<slot(EntityKind::polar_bear)>(payload);
    case EntityKind::mooshroom: return contracts::get<slot(EntityKind::mooshroom)>(payload);
    case EntityKind::sniffer: return contracts::get<slot(EntityKind::sniffer)>(payload);
    case EntityKind::wandering_trader: return contracts::get<slot(EntityKind::wandering_trader)>(payload);
    case EntityKind::wither: return contracts::get<slot(EntityKind::wither)>(payload);
    case EntityKind::snow_golem: return contracts::get<slot(EntityKind::snow_golem)>(payload);
    case EntityKind::shulker: return contracts::get<slot(EntityKind::shulker)>(payload);
    case EntityKind::guardian: return contracts::get<slot(EntityKind::guardian)>(payload);
    case EntityKind::elder_guardian: return contracts::get<slot(EntityKind::elder_guardian)>(payload);
    case EntityKind::phantom: return contracts::get<slot(EntityKind::phantom)>(payload);
    case EntityKind::pillager: return contracts::get<slot(EntityKind::pillager)>(payload);
    case EntityKind::vindicator: return contracts::get<slot(EntityKind::vindicator)>(payload);
    case EntityKind::evoker: return contracts::get<slot(EntityKind::evoker)>(payload);
    case EntityKind::ravager: return contracts::get<slot(EntityKind::ravager)>(payload);
    case EntityKind::vex: return contracts::get<slot(EntityKind::vex)>(payload);
    case EntityKind::illusioner: return contracts::get<slot(EntityKind::illusioner)>(payload);
    case EntityKind::villager: return contracts::get<slot(EntityKind::villager)>(payload);
    case EntityKind::breeze: return contracts::get<slot(EntityKind::breeze)>(payload);
    case EntityKind::witch: return contracts::get<slot(EntityKind::witch)>(payload);
    case EntityKind::warden: return contracts::get<slot(EntityKind::warden)>(payload);
    default: throw std::bad_variant_access{};
    }
}

auto& spider_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::spider: return contracts::get<slot(EntityKind::spider)>(payload);
    case EntityKind::cave_spider: return contracts::get<slot(EntityKind::cave_spider)>(payload);
    default: throw std::bad_variant_access{};
    }
}

auto& fish_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::cod: return contracts::get<slot(EntityKind::cod)>(payload);
    case EntityKind::salmon: return contracts::get<slot(EntityKind::salmon)>(payload);
    case EntityKind::tropical_fish: return contracts::get<slot(EntityKind::tropical_fish)>(payload);
    case EntityKind::pufferfish: return contracts::get<slot(EntityKind::pufferfish)>(payload);
    default: throw std::bad_variant_access{};
    }
}

auto& animal_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::chicken: return contracts::get<slot(EntityKind::chicken)>(payload);
    case EntityKind::cow: return contracts::get<slot(EntityKind::cow)>(payload);
    case EntityKind::sheep: return contracts::get<slot(EntityKind::sheep)>(payload);
    case EntityKind::pig: return contracts::get<slot(EntityKind::pig)>(payload);
    default: throw std::bad_variant_access{};
    }
}

bool valid_animal_record(EntityHeader e, EntityKind kind, const AnimalPayload& payload, const AnimalTraits& traits) {
    if (payload.restored_hurt && (payload.restored_hurt > 10 || payload.injury.dead(kind) || payload.injury.hurt_time ||
                                  payload.snow_contact || (!traits.mobile && payload.activity != animal::BreedActivity{}))) return false;
    if (payload.player_credit > player_credit_ticks || (payload.player_credit && payload.injury.dead(kind))) return false;
    if (!payload.valid_variant(kind)) return false;
    if (const auto& r = payload.pig.read(); r.active() && (kind != EntityKind::pig || !r.valid() ||
        (r.rider != contracts::PlayerKey{} && (payload.timers.age < 0 || payload.injury.dead(kind))))) return false;
    if (!payload.valid_snow_contact(kind)) return false;
    if (payload.fixed_profile()) {
        if (payload.injury.active() && !payload.fixed_wound()) return false;
        if (!payload.injury.valid(kind) || payload.timers.arrow_fire > max_creature_fire) return false;
    }
    if (payload.timers.grazing && payload.activity.origin == animal::BreedOrigin::stationary) return false;
    if (payload.wool_color && (kind != EntityKind::sheep || payload.wool_color > 15)) return false;
    if (payload.sheared && (kind != EntityKind::sheep || payload.timers.age < 0)) return false;
    if (payload.food_follow.present() && !payload.activity.walking()) return false;
    if (const auto& l = payload.leisure; l.present() &&
        (!l.valid() || (!payload.activity.walking() && (payload.activity.origin != animal::BreedOrigin::born || l.way != AnimalLeisure::Way::none)))) return false;
    if (payload.activity != animal::BreedActivity{}) {
        e.kind = kind; // During decode the header still has the old variant.
        return animal::valid_breeding_activity(e, payload, traits.floating);
    }
    const auto species = *animal_species(kind);
    // One that stands still keeps the speed that a slime block or a boat gave
    // it, and the depth a piston has lowered it by (push_slime, lift_kinds).
    const bool motion = valid_velocity(e.velocity);
    if (traits.held_motion) {
        // A piston, a wall or a seat can take its motion after its turn; the
        // next one ends the state.
        if (!std::isfinite(e.fall_distance) || e.fall_distance < 0) return false;
    } else if (!payload.no_gravity || !std::isfinite(e.fall_distance) || e.fall_distance < 0) return false;
    return e.seeded && motion && contracts::finite(e.piston_push) &&
           animal::valid({species, payload.timers, e.own_random});
}
} // namespace

bool FishActivity::valid(contracts::FishSpecies species) const noexcept {
    if (goal > FishGoal::panic || !(speed >= 0 && speed <= 64.f) || std::signbit(speed) ||
        school_delay > 240 || leader.value == UINT64_MAX || (leader.value && school_delay) ||
        (species == contracts::FishSpecies::pufferfish && (leader.value || school_delay))) return false;
    if (goal == FishGoal::idle)
        return !path_ticks && !repath_ticks && !speed && target == BlockPos{} && waypoint == BlockPos{};
    const auto cell = [](BlockPos p) { return contracts::within_border(p) && p.y >= -4096 && p.y <= 4096; };
    return (goal != FishGoal::follow || leader.value) && path_ticks > 0 && path_ticks <= 120 &&
           repath_ticks <= 10 && cell(target) && cell(waypoint);
}

bool FishingPayload::valid() const noexcept {
    if (owner == contracts::PlayerKey{} || owner == target_player ||
        (target.value && target_player != contracts::PlayerKey{}) ||
        !std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(angle) ||
        std::abs(yaw) > 360 || std::abs(pitch) > 90 || ground_ticks >= 1200 ||
        out_of_water > 10 || wait > 600 || approach > 80 || nibble > 40) return false;
    if (state == FishingState::bobbing)
        return !attached() && (bool(wait) + bool(approach) + bool(nibble) <= 1);
    return (state == FishingState::flying || (state == FishingState::hooked && attached())) &&
           !wait && !approach && !nibble && !out_of_water && angle == 0 && open_water && !submerged;
}

bool FireballPayload::valid(EntityKind kind) const noexcept {
    // The per-axis speed bound stays closed after .95f drag, even
    // when acceleration follows an axis at the speed limit.
    if (!(std::abs(acceleration) <= 3.) || !std::isfinite(yaw) || !(std::abs(pitch) <= 90.f) ||
        (in_water && !launched)) return false;
    if (kind == EntityKind::shulker_bullet)
        return guidance.read().valid() && acceleration == 0. && !power && !in_water && item == contracts::ItemStack{};
    if (guidance.read() != contracts::BulletGuidance{}) return false;
    if (kind == EntityKind::wither_skull) return power <= 1 && item == contracts::ItemStack{};
    if (kind == EntityKind::llama_spit)
        return acceleration == 0. && !power && !in_water && item == contracts::ItemStack{};
    if (kind == EntityKind::wind_charge || kind == EntityKind::breeze_wind_charge)
        return !power && item == contracts::ItemStack{} && !in_water;
    if (kind == EntityKind::dragon_fireball) return !power && item == contracts::ItemStack{};
    if (kind != EntityKind::fireball && kind != EntityKind::small_fireball) return false;
    return power <= contracts::max_creeper_radius && (kind == EntityKind::fireball || !power) &&
           item.count == 1 && items::valid(item.item) && items::valid_damage(item);
}

bool AreaCloudPayload::valid() const noexcept {
    if (dragon_breath()) {
        if (lingering() || dragon_mode > DragonCloud::perched || age >= lifetime() || !effects.empty() ||
            victims.size() > UINT16_MAX || !(radius >= 0.f)) return false;
        if (dragon_mode == DragonCloud::perched) {
            if (dragon_owner == entity::Uuid{} || radius > 5.f) return false;
        } else {
            const auto active = age < wait_ticks() ? 0U : age - wait_ticks() + 1;
            // A bottle can drain an owned cloud in a loaded column
            // where entities will not check for expiry until later.
            if (active && radius < .5f && dragon_owner == entity::Uuid{}) return false;
            // Addition is repeated at float precision. Bottle use can
            // reduce the radius before or after any individual addition.
            if (radius > 3.f + active * (4.f / 600.f) + (active ? .0002f : 0.f)) return false;
        }
        for (std::size_t i = 0; i < victims.size(); ++i) {
            const auto& v = victims[i];
            if (v.until <= age || v.until < wait_ticks() + cooldown || v.until > age + cooldown ||
                v.until % interval || (!v.player && (v.high || !v.low))) return false;
            if (i) {
                const auto& previous = victims[i - 1];
                if (std::tie(previous.player, previous.high, previous.low) >= std::tie(v.player, v.high, v.low))
                    return false;
            }
        }
        return true;
    }
    if (dragon_owner != entity::Uuid{}) return false;
    const bool held = lingering();
    const float initial = held ? 3.f : 2.5f;
    const unsigned limit = held ? 4 : 3;
    if (age >= lifetime() || !(radius >= .5f && radius <= initial) || victims.size() > limit) return false;
    if (held) {
        const auto& dose = potion.read();
        const auto& item = dose.potion;
        if (!effects.empty() || item.item != items::lingering_potion || item.count != 1 || item.damage ||
            item.components.empty() || !item.components.removed().empty() || (dose.color >> 24) != 255)
            return false;
    } else if (effects.empty() || !living::valid_effects(effects)) return false;
    for (const auto& effect : effects)
        if (effect.levels.size() != 1) return false;
    if (age < wait) return radius == initial && victims.empty();
    // Each active tick shrinks the cloud before contact. With no contacts
    // the radius first falls below 0.5 at age 509 or 249 respectively.
    if (age >= (held ? 509 : 249)) return false;
    const float baseline = initial + (age - wait + 1) * (held ? potion_decay : decay);
    const auto uses = std::round((radius - baseline) / on_use);
    if (uses < victims.size() || uses > limit || std::abs(radius - (baseline + uses * on_use)) > .00004f)
        return false;
    for (std::size_t i = 0; i < victims.size(); ++i) {
        const auto& v = victims[i];
        if (v.until <= age || v.until < wait + cooldown || v.until > age + cooldown || v.until % interval ||
            (!v.player && (v.high || !v.low))) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (victims[j].player == v.player && victims[j].high == v.high && victims[j].low == v.low)
                return false;
    }
    return true;
}

bool HostileMobPayload::valid_body(float maximum, std::uint8_t pace) const noexcept {
    if (!(health >= 0.f && health <= maximum) || std::signbit(health) ||
        !std::isfinite(yaw) || !std::isfinite(head_yaw) || !(std::abs(pitch) <= 90.f) ||
        (follow_bonus && !std::isfinite(*follow_bonus))) return false;
    if (hurt_time > 10 || death_time >= 20 || (death_time && health) ||
        player_credit > player_credit_ticks || (player_credit && !health) ||
        !activity.valid(std::numeric_limits<float>::max(), protected_hit(), pace)) return false;
    return !no_ai || (!activity.hunting() && !activity.attack_delay && !activity.search_delay);
}

bool AirborneAttack::valid(EntityKind kind, bool no_ai) const noexcept {
    if (restored_hurt > 10) return false;
    if (kind == EntityKind::blaze) {
        if (power || destination || move_delay || charge || volley > 4 || next_shot > 100 ||
            height_delay > 100 || !std::isfinite(height_offset)) return false;
        if (volley && (!next_shot || next_shot > (volley == 1 ? 60 : 6))) return false;
        return !no_ai || (!volley && !next_shot && !height_delay && height_offset == 0);
    }
    if (kind != EntityKind::ghast || power > contracts::max_creeper_radius ||
        volley || next_shot || height_delay || height_offset != 0 || std::signbit(height_offset) ||
        charge < -40 || charge > 19 || move_delay > 6 || (move_delay && !destination)) return false;
    if (destination && (!contracts::within_border(*destination) ||
        !(destination->y >= -200000. && destination->y <= 200000.))) return false;
    return !no_ai || (!destination && !charge);
}

bool BreezeState::valid() const noexcept {
    if (landing && (!contracts::within_border(*landing) || landing->y < -4096 || landing->y > 4096)) return false;
    return jump_cooldown <= 201 && shoot <= 101 && charging <= 16 && recovering <= 5 &&
           shoot_cooldown <= 11 && inhaling <= 11 && sliding <= 60 && restored_hurt <= 10 &&
           (!inhaling || landing) && !(charging && recovering) && !(sliding && landing);
}

bool GroundMobPayload::valid(EntityKind kind) const noexcept {
    const bool chasing = activity.target != contracts::PlayerKey{};
    const bool hunting = victim != entity::Uuid{};
    const bool angry = angry_at != contracts::PlayerKey{};
    if ((hunting && (no_ai || chasing)) || activity.victim != entity::Uuid{}) return false;
    if (equipped_kind(kind)) {
        if ((kind == EntityKind::piglin || kind == EntityKind::piglin_brute) ?
            angry != (anger_time != 0) : angry || anger_time) return false;
        if (!std::holds_alternative<EquipmentRecord>(role_.read()) || wake_ticks ||
            player_created || slime != SlimeState{} || enderman != EndermanState{} || warden != WardenRecord{} ||
            ((hunting || chasing) && peaceful_equipped(kind) &&
             kind != EntityKind::wolf && kind != EntityKind::bee &&
             kind != EntityKind::panda && kind != EntityKind::polar_bear &&
             kind != EntityKind::fox && kind != EntityKind::rabbit &&
             !(hunting && (kind == EntityKind::axolotl || kind == EntityKind::frog || kind == EntityKind::ocelot)))) return false;
        const auto& a = equipped();
        const auto type = ground_species(kind);
        const auto limit = (kind == EntityKind::horse || pack_kind(kind)) && health == 53.f ? 53.f : a.profile.maximum(type);
        return a.valid(type) && valid_body(limit, detail::attack_interval(kind)) && !(a.cooled && activity.arrow_fire) &&
               (!a.restored_hurt || (health > 0.f && !hurt_time));
    }
    if (kind == EntityKind::villager) {
        if (!std::holds_alternative<VillageRecord>(role_.read()) || hunting || chasing || angry || anger_time ||
            wake_ticks || player_created || slime != SlimeState{} || enderman != EndermanState{} ||
            warden != WardenRecord{} || !valid_body(20.f)) return false;
        const auto& r = villager();
        return r.valid(false) && !(r.cooled && activity.arrow_fire) && (!r.restored_hurt || (health > 0.f && !hurt_time));
    }
    if (kind == EntityKind::breeze) {
        if (!std::holds_alternative<BreezeState>(role_.read()) || angry || anger_time || wake_ticks ||
            player_created || slime != SlimeState{} || enderman != EndermanState{} || warden != WardenRecord{} ||
            !valid_body(30.f)) return false;
        const auto& a = breeze();
        return a.valid() && (!a.reversed_attributes || (follow_bonus && a.speed_attribute)) &&
               !(a.cooled && activity.arrow_fire) && (!no_ai || !a.sliding) &&
               (!a.restored_hurt || (health > 0.f && !hurt_time));
    }
    if (kind == EntityKind::cat) {
        if (!std::holds_alternative<CatState>(role_.read()) || angry || anger_time || wake_ticks || chasing ||
            player_created || slime != SlimeState{} || enderman != EndermanState{} || warden != WardenRecord{} ||
            !valid_body(10.f)) return false;
        const auto& c = cat();
        return c.profile.valid() && c.courtship <= 60 && c.follow_delay <= 10 && c.flee_ticks <= 100 &&
               (!c.courtship || c.mate != entity::Uuid{}) && !(c.crouching && c.sprinting) &&
               (!c.sitting_pose || c.profile.owner) &&
               (!no_ai || (!c.courtship && !c.follow_delay && !c.flee_ticks && c.mate == entity::Uuid{} &&
                           !c.crouching && !c.sprinting)) && !(c.cooled && activity.arrow_fire) &&
               (!c.restored_hurt || (c.restored_hurt <= 10 && health > 0.f && !hurt_time));
    }
    if (kind == EntityKind::witch) {
        if (!std::holds_alternative<WitchState>(role_.read()) || angry || anger_time || wake_ticks ||
            player_created || slime != SlimeState{} || enderman != EndermanState{} || warden != WardenRecord{} ||
            activity.attack_delay || !valid_body(26.f)) return false;
        const auto& w = witch();
        return w.drink <= WitchDrink::swiftness && w.remaining <= 32 && (!w.remaining || w.drinking()) &&
               w.next_throw <= 60 && w.seen <= 5 && (!w.seen || hunting || chasing) &&
               (!no_ai || (!w.next_throw && !w.drinking())) && !(w.cooled && activity.arrow_fire) &&
               (!w.restored_hurt || (w.restored_hurt <= 10 && health > 0.f && !hurt_time));
    }
    if (kind == EntityKind::blaze || kind == EntityKind::ghast) {
        const bool blaze = kind == EntityKind::blaze;
        return !angry && !anger_time && !wake_ticks && !player_created && slime == SlimeState{} &&
               enderman == EndermanState{} && warden == WardenRecord{} &&
               !activity.waypoint && (blaze || !activity.attack_delay) &&
               std::holds_alternative<AirborneAttack>(role_.read()) &&
               (!airborne().restored_hurt || (health > 0.f && !hurt_time)) &&
               (!airborne().cooled || !activity.arrow_fire) &&
               airborne().valid(kind, no_ai) && valid_body(blaze ? 20.f : 10.f);
    }
    if (role_ != ActorState<Role>{}) return false;
    if (kind == EntityKind::warden) {
        const auto& state = warden.read();
        return !angry && !anger_time && !wake_ticks && !player_created && slime == SlimeState{} &&
               enderman == EndermanState{} && state.valid() && valid_body(500.f) &&
               (!no_ai || state.action == WardenAction::idle) &&
               (!state.buried() || (!chasing && !hunting));
    }
    if (warden != WardenRecord{}) return false;
    if (kind == EntityKind::enderman) {
        const auto& state = enderman;
        if (slime != SlimeState{} || wake_ticks || player_created || (angry && !anger_time) ||
            state.carried.is_unloaded() || !BlockState::decode(state.carried.raw()) ||
            state.gaze_ticks > 5 || state.chase_ticks > 30) return false;
        if (state.restored_hurt && (state.restored_hurt > 10 || hurt_time || !health)) return false;
        if (state.gaze_ticks && (!chasing || state.aggressive || !state.stared)) return false;
        if (state.chase_ticks && !chasing) return false;
        if ((state.stared || state.aggressive) && (no_ai || (!chasing && !hunting))) return false;
        return valid_body(40.f);
    }
    if (enderman != EndermanState{}) return false;
    if (kind == EntityKind::slime || kind == EntityKind::magma_cube) {
        // A 769 summon can start at 20. An egg's size override can
        // temporarily retain the original 1, 4 or 16 point ceiling.
        const auto maximum = std::max(slime.maximum(), health == 20.f ? 20.f : 16.f);
        return slime.size && slime.size <= 127 && !angry && !anger_time && !wake_ticks && !player_created &&
               !activity.attack_delay && slime.jump_delay <= (kind == EntityKind::magma_cube ? 116 : 29) &&
               slime.turn_delay <= 99 && (!no_ai || (!slime.jump_delay && !slime.turn_delay)) &&
               valid_body(maximum);
    }
    if (slime != SlimeState{}) return false;
    switch (kind) {
    case EntityKind::silverfish:
        return valid_body(8.f) && !angry && !anger_time && !player_created && wake_ticks <= 20;
    case EntityKind::iron_golem:
        return valid_body(100.f) && !wake_ticks && anger_time <= 780 && angry == (anger_time != 0) &&
               (!player_created || !angry) && (!chasing || activity.target == angry_at);
    default: return false;
    }
}

bool SpiderPayload::valid(EntityKind kind) const noexcept {
    return (kind == EntityKind::spider || kind == EntityKind::cave_spider) &&
           valid_body(kind == EntityKind::spider ? 16.f : 12.f);
}

bool CreeperPayload::valid() const noexcept {
    return valid_body(20.f) && explosion_radius <= contracts::max_creeper_radius &&
           (swell_dir == -1 || swell_dir == 1) && (!swell || swell < fuse);
}

bool FishPayload::valid(contracts::FishSpecies species) const noexcept {
    if (!valid_fish_form(species, variant, puff)) return false;
    if (!activity.valid(species) || ((no_ai || !health) && activity.present())) return false;
    if (!(health >= 0.f && health <= 3.f) || std::signbit(health) || !std::isfinite(yaw) ||
        !std::isfinite(head_yaw) || !(std::abs(pitch) <= 90.f) ||
        (follow_bonus && !std::isfinite(*follow_bonus))) return false;
    if (hurt_time > 10 || death_time >= 20 || (death_time && health > 0.f) ||
        restored_hurt > 10 || (restored_hurt && (!health || hurt_time)) ||
        player_credit > player_credit_ticks || (player_credit && !health) ||
        !std::isfinite(last_hit) || std::signbit(last_hit) || (!hurt_time && last_hit)) return false;
    if (zero_chances && !follow_bonus) return false;
    if (fire < -1 || idle_ticks > 601) return false;
    if ((inflate_ticks || deflate_ticks) && (species != contracts::FishSpecies::pufferfish || no_ai)) return false;
    // The second deflation transition uses the original timer.
    return inflate_ticks <= 41 && deflate_ticks <= 101 && !(inflate_ticks && deflate_ticks) &&
           (!deflate_ticks || puff == 1 || (puff == 2 && deflate_ticks <= 61));
}


GroundMobPayload& Entity::mob() { return ground_payload(kind, payload_); }
const GroundMobPayload& Entity::mob() const { return ground_payload(kind, payload_); }
SpiderPayload& Entity::spider() { return spider_payload(kind, payload_); }
const SpiderPayload& Entity::spider() const { return spider_payload(kind, payload_); }
FireballPayload& Entity::fireball() { return fireball_payload(kind, payload_); }
const FireballPayload& Entity::fireball() const { return fireball_payload(kind, payload_); }
FishPayload& Entity::fish() { return fish_payload(kind, payload_); }
const FishPayload& Entity::fish() const { return fish_payload(kind, payload_); }

AnimalPayload& Entity::animal() { return animal_payload(kind, payload_); }
const AnimalPayload& Entity::animal() const { return animal_payload(kind, payload_); }

bool EyePayload::valid() const noexcept {
    return (guided || (!survives && aim == contracts::Vec3{})) && item.count == 1 &&
           std::isfinite(yaw) && std::isfinite(pitch) && contracts::finite(aim) &&
           std::abs(aim.x) <= 30000016. && std::abs(aim.z) <= 30000016. && std::abs(aim.y) <= 200016. &&
           !item.empty() && item.count <= contracts::max_stack_size;
}

bool OminousItemPayload::valid() const noexcept {
    return std::isfinite(yaw) && std::abs(pitch) <= 90.f &&
           (item == ItemStack{} || (!item.empty() && item.count <= contracts::max_stack_size));
}

void Entity::set_kind(EntityKind k) {
    switch (k) {
    case EntityKind::horse: {
        auto& m = payload_.emplace<slot(EntityKind::horse)>();
        m.health = 53.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::horse);
        break;
    }
    case EntityKind::armor_stand: {
        auto& m = payload_.emplace<slot(EntityKind::armor_stand)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::armor_stand);
        break;
    }
    case EntityKind::camel: {
        auto& m = payload_.emplace<slot(EntityKind::camel)>();
        m.health = 32.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::camel);
        break;
    }
    case EntityKind::allay: {
        auto& m = payload_.emplace<slot(EntityKind::allay)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::allay);
        break;
    }
    case EntityKind::hoglin: {
        auto& m = payload_.emplace<slot(EntityKind::hoglin)>();
        m.health = 40.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::hoglin);
        break;
    }
    case EntityKind::piglin: {
        auto& m = payload_.emplace<slot(EntityKind::piglin)>();
        m.health = 16.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::piglin);
        break;
    }
    case EntityKind::piglin_brute: {
        auto& m = payload_.emplace<slot(EntityKind::piglin_brute)>();
        m.health = 50.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::piglin_brute);
        break;
    }
    case EntityKind::zoglin: {
        auto& m = payload_.emplace<slot(EntityKind::zoglin)>();
        m.health = 40.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::zoglin);
        break;
    }
    case EntityKind::strider: {
        auto& m = payload_.emplace<slot(EntityKind::strider)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::strider);
        break;
    }
    case EntityKind::donkey: {
        auto& m = payload_.emplace<slot(EntityKind::donkey)>();
        m.health = 53.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::donkey);
        break;
    }
    case EntityKind::mule: {
        auto& m = payload_.emplace<slot(EntityKind::mule)>();
        m.health = 53.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::mule);
        break;
    }
    case EntityKind::skeleton_horse: {
        auto& m = payload_.emplace<slot(EntityKind::skeleton_horse)>();
        m.health = 15.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::skeleton_horse);
        break;
    }
    case EntityKind::zombie_horse: {
        auto& m = payload_.emplace<slot(EntityKind::zombie_horse)>();
        m.health = 15.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::zombie_horse);
        break;
    }
    case EntityKind::llama: {
        auto& m = payload_.emplace<slot(EntityKind::llama)>();
        m.health = 53.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::llama);
        break;
    }
    case EntityKind::trader_llama: {
        auto& m = payload_.emplace<slot(EntityKind::trader_llama)>();
        m.health = 53.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::trader_llama);
        break;
    }
    case EntityKind::happy_ghast: {
        auto& m = payload_.emplace<slot(EntityKind::happy_ghast)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::happy_ghast);
        break;
    }
    case EntityKind::pillager: {
        auto& m = payload_.emplace<slot(EntityKind::pillager)>();
        m.health = 24.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::pillager);
        break;
    }
    case EntityKind::vindicator: {
        auto& m = payload_.emplace<slot(EntityKind::vindicator)>();
        m.health = 24.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::vindicator);
        break;
    }
    case EntityKind::evoker: {
        auto& m = payload_.emplace<slot(EntityKind::evoker)>();
        m.health = 24.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::evoker);
        break;
    }
    case EntityKind::ravager: {
        auto& m = payload_.emplace<slot(EntityKind::ravager)>();
        m.health = 100.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::ravager);
        break;
    }
    case EntityKind::vex: {
        auto& m = payload_.emplace<slot(EntityKind::vex)>();
        m.health = 14.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::vex);
        break;
    }
    case EntityKind::illusioner: {
        auto& m = payload_.emplace<slot(EntityKind::illusioner)>();
        m.health = 32.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::illusioner);
        break;
    }
    case EntityKind::wither: {
        auto& m = payload_.emplace<slot(EntityKind::wither)>();
        m.health = 300.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::wither);
        break;
    }
    case EntityKind::snow_golem: {
        auto& m = payload_.emplace<slot(EntityKind::snow_golem)>();
        m.health = 4.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::snow_golem);
        break;
    }
    case EntityKind::shulker: {
        auto& m = payload_.emplace<slot(EntityKind::shulker)>();
        m.health = 30.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::shulker);
        break;
    }
    case EntityKind::guardian: {
        auto& m = payload_.emplace<slot(EntityKind::guardian)>();
        m.health = 30.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::guardian);
        break;
    }
    case EntityKind::elder_guardian: {
        auto& m = payload_.emplace<slot(EntityKind::elder_guardian)>();
        m.health = 80.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::elder_guardian);
        break;
    }
    case EntityKind::phantom: {
        auto& m = payload_.emplace<slot(EntityKind::phantom)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::phantom);
        break;
    }
    case EntityKind::bat: {
        auto& m = payload_.emplace<slot(EntityKind::bat)>();
        m.health = 6.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::bat);
        break;
    }
    case EntityKind::parrot: {
        auto& m = payload_.emplace<slot(EntityKind::parrot)>();
        m.health = 6.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::parrot);
        break;
    }
    case EntityKind::wolf: {
        auto& m = payload_.emplace<slot(EntityKind::wolf)>();
        m.health = 8.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::wolf);
        break;
    }
    case EntityKind::ocelot: {
        auto& m = payload_.emplace<slot(EntityKind::ocelot)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::ocelot);
        break;
    }
    case EntityKind::turtle: {
        auto& m = payload_.emplace<slot(EntityKind::turtle)>();
        m.health = 30.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::turtle);
        break;
    }
    case EntityKind::squid: {
        auto& m = payload_.emplace<slot(EntityKind::squid)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::squid);
        break;
    }
    case EntityKind::glow_squid: {
        auto& m = payload_.emplace<slot(EntityKind::glow_squid)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::glow_squid);
        break;
    }
    case EntityKind::dolphin: {
        auto& m = payload_.emplace<slot(EntityKind::dolphin)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::dolphin);
        break;
    }
    case EntityKind::axolotl: {
        auto& m = payload_.emplace<slot(EntityKind::axolotl)>();
        m.health = 14.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::axolotl);
        break;
    }
    case EntityKind::frog: {
        auto& m = payload_.emplace<slot(EntityKind::frog)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::frog);
        break;
    }
    case EntityKind::tadpole: {
        auto& m = payload_.emplace<slot(EntityKind::tadpole)>();
        m.health = 6.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::tadpole);
        break;
    }
    case EntityKind::bee: {
        auto& m = payload_.emplace<slot(EntityKind::bee)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::bee);
        break;
    }
    case EntityKind::armadillo: {
        auto& m = payload_.emplace<slot(EntityKind::armadillo)>();
        m.health = 12.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::armadillo);
        break;
    }
    case EntityKind::goat: {
        auto& m = payload_.emplace<slot(EntityKind::goat)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::goat);
        break;
    }
    case EntityKind::panda: {
        auto& m = payload_.emplace<slot(EntityKind::panda)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::panda);
        break;
    }
    case EntityKind::fox: {
        auto& m = payload_.emplace<slot(EntityKind::fox)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::fox);
        break;
    }
    case EntityKind::rabbit: {
        auto& m = payload_.emplace<slot(EntityKind::rabbit)>();
        m.health = 3.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::rabbit);
        break;
    }
    case EntityKind::polar_bear: {
        auto& m = payload_.emplace<slot(EntityKind::polar_bear)>();
        m.health = 30.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::polar_bear);
        break;
    }
    case EntityKind::mooshroom: {
        auto& m = payload_.emplace<slot(EntityKind::mooshroom)>();
        m.health = 10.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::mooshroom);
        break;
    }
    case EntityKind::sniffer: {
        auto& m = payload_.emplace<slot(EntityKind::sniffer)>();
        m.health = 14.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::sniffer);
        break;
    }
    case EntityKind::wandering_trader: {
        auto& m = payload_.emplace<slot(EntityKind::wandering_trader)>();
        m.health = 20.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::wandering_trader);
        break;
    }
    case EntityKind::giant: {
        auto& m = payload_.emplace<slot(EntityKind::giant)>();
        m.health = 100.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::giant);
        break;
    }
    case EntityKind::creaking: {
        auto& m = payload_.emplace<slot(EntityKind::creaking)>();
        m.health = 1.f;
        m.edit_equipped().profile = contracts::EquipmentProfile::initial(contracts::GroundSpecies::creaking);
        break;
    }
    case EntityKind::item: payload_.emplace<ItemPayload>(); break;
    case EntityKind::falling_block: payload_.emplace<FallingPayload>(); break;
    case EntityKind::primed_tnt: payload_.emplace<TntPayload>(); break;
    case EntityKind::arrow: payload_.emplace<ArrowPayload>(); break;
    case EntityKind::snowball: payload_.emplace<SnowballPayload>(); break;
    case EntityKind::egg: payload_.emplace<EggPayload>(); break;
    case EntityKind::splash: payload_.emplace<SplashPayload>(); break;
    case EntityKind::experience_bottle: payload_.emplace<ExperienceBottlePayload>(); break;
    case EntityKind::ender_pearl: payload_.emplace<EnderPearlPayload>(); break;
    case EntityKind::endermite: payload_.emplace<EndermitePayload>(); break;
    case EntityKind::villager:
        payload_.emplace<slot(EntityKind::villager)>().health = 20.f;
        ground_payload(k, payload_).edit_villager();
        break;
    case EntityKind::zombie_villager: payload_.emplace<ZombieVillagerPayload>(); break;
    case EntityKind::husk: payload_.emplace<HuskPayload>(); break;
    case EntityKind::wither_skeleton: payload_.emplace<WitherSkeletonPayload>(); break;
    case EntityKind::zombie: payload_.emplace<ZombiePayload>(); break;
    case EntityKind::drowned: payload_.emplace<DrownedPayload>(); break;
    case EntityKind::zombified_piglin: payload_.emplace<ZombifiedPiglinPayload>(); break;
    case EntityKind::trident: payload_.emplace<TridentPayload>(); break;
    case EntityKind::skeleton: payload_.emplace<SkeletonPayload>(); break;
    case EntityKind::stray: payload_.emplace<StrayPayload>(); break;
    case EntityKind::bogged: payload_.emplace<BoggedPayload>(); break;
    case EntityKind::cod: payload_.emplace<slot(EntityKind::cod)>(); break;
    case EntityKind::salmon: payload_.emplace<slot(EntityKind::salmon)>().variant = 1; break;
    case EntityKind::tropical_fish: payload_.emplace<slot(EntityKind::tropical_fish)>(); break;
    case EntityKind::pufferfish: payload_.emplace<slot(EntityKind::pufferfish)>(); break;
    case EntityKind::fishing_bobber: payload_.emplace<FishingPayload>(); break;
    case EntityKind::area_effect_cloud: payload_.emplace<AreaCloudPayload>(); break;
    case EntityKind::eye_of_ender:
        payload_.emplace<EyePayload>().item = ItemStack{items::ender_eye,1};
        break;
    case EntityKind::ominous_item_spawner: payload_.emplace<OminousItemPayload>(); break;
    case EntityKind::evoker_fangs: payload_.emplace<FangPayload>(); break;
    case EntityKind::interaction: payload_.emplace<slot(EntityKind::interaction)>(); break;
    case EntityKind::marker: payload_.emplace<slot(EntityKind::marker)>(); break;
    case EntityKind::item_display: payload_.emplace<slot(EntityKind::item_display)>(); break;
    case EntityKind::block_display: payload_.emplace<slot(EntityKind::block_display)>(); break;
    case EntityKind::text_display: payload_.emplace<slot(EntityKind::text_display)>(); break;
    case EntityKind::item_frame: payload_.emplace<slot(EntityKind::item_frame)>(); break;
    case EntityKind::glow_item_frame: payload_.emplace<slot(EntityKind::glow_item_frame)>(); break;
    case EntityKind::painting: payload_.emplace<slot(EntityKind::painting)>(); break;
    case EntityKind::silverfish: payload_.emplace<slot(EntityKind::silverfish)>().health = 8.f; break;
    case EntityKind::iron_golem: payload_.emplace<slot(EntityKind::iron_golem)>().health = 100.f; break;
    case EntityKind::enderman: payload_.emplace<slot(EntityKind::enderman)>().health = 40.f; break;
    case EntityKind::witch:
        payload_.emplace<slot(EntityKind::witch)>().health = 26.f;
        ground_payload(k, payload_).edit_witch();
        break;
    case EntityKind::breeze:
        payload_.emplace<slot(EntityKind::breeze)>().health = 30.f;
        ground_payload(k, payload_).edit_breeze();
        break;
    case EntityKind::cat:
        payload_.emplace<slot(EntityKind::cat)>().health = 10.f;
        ground_payload(k, payload_).edit_cat();
        break;
    case EntityKind::blaze: payload_.emplace<slot(EntityKind::blaze)>(); break;
    case EntityKind::ghast:
        payload_.emplace<slot(EntityKind::ghast)>().health = 10.f;
        ground_payload(k, payload_).edit_airborne().power = 1;
        break;
    case EntityKind::warden: payload_.emplace<slot(EntityKind::warden)>().health = 500.f; break;
    case EntityKind::slime: case EntityKind::magma_cube:
        if (k == EntityKind::slime) payload_.emplace<slot(EntityKind::slime)>();
        else payload_.emplace<slot(EntityKind::magma_cube)>();
        ground_payload(k, payload_).slime.size = 1;
        ground_payload(k, payload_).health = 1.f;
        break;
    case EntityKind::spider: payload_.emplace<slot(EntityKind::spider)>(); break;
    case EntityKind::cave_spider: payload_.emplace<slot(EntityKind::cave_spider)>().health = 12.f; break;
    case EntityKind::creeper: payload_.emplace<CreeperPayload>(); break;
    case EntityKind::wind_charge:
        payload_.emplace<slot(EntityKind::wind_charge)>().acceleration = 0.;
        break;
    case EntityKind::breeze_wind_charge:
        payload_.emplace<slot(EntityKind::breeze_wind_charge)>().acceleration = 0.;
        break;
    case EntityKind::llama_spit:
        payload_.emplace<slot(EntityKind::llama_spit)>().acceleration = 0.;
        break;
    case EntityKind::shulker_bullet:
        payload_.emplace<slot(EntityKind::shulker_bullet)>().acceleration = 0.;
        break;
    case EntityKind::wither_skull: payload_.emplace<slot(EntityKind::wither_skull)>(); break;
    case EntityKind::dragon_fireball: payload_.emplace<slot(EntityKind::dragon_fireball)>(); break;
    case EntityKind::small_fireball:
        payload_.emplace<slot(EntityKind::small_fireball)>().item = {items::fire_charge, 1};
        break;
    case EntityKind::fireball: {
        auto& f = payload_.emplace<slot(EntityKind::fireball)>();
        f.item = {items::fire_charge, 1};
        f.power = 1;
        break;
    }
    case EntityKind::ender_dragon: payload_.emplace<DragonRecord>(); break;
    case EntityKind::end_crystal: payload_.emplace<CrystalPayload>(); break;
    case EntityKind::lightning_bolt: payload_.emplace<LightningPayload>(); break;
    case EntityKind::firework_rocket: payload_.emplace<FireworkRocketPayload>(); break;
    case EntityKind::minecart: payload_.emplace<MinecartPayload>(); break;
    case EntityKind::boat: payload_.emplace<BoatPayload>(); break;
    case EntityKind::experience_orb: payload_.emplace<OrbPayload>(); break;
    case EntityKind::chicken: payload_.emplace<slot(EntityKind::chicken)>(); break;
    case EntityKind::cow: payload_.emplace<slot(EntityKind::cow)>(); break;
    case EntityKind::sheep: payload_.emplace<slot(EntityKind::sheep)>(); break;
    case EntityKind::pig: payload_.emplace<slot(EntityKind::pig)>(); break;
    default: throw std::invalid_argument("entity kind");
    }
    kind = k;
    extra_.reset();
}

const EntityTags& Entity::projectile_tags() const noexcept {
    static const EntityTags none;
    if (!own_tag_slot()) return labels;
    if (undead_family() && matches_kind()) return undead().loadout.tags();
    if (directional_projectile() && matches_kind()) return fireball().tags;
    if (kind == EntityKind::trident && matches_kind()) return trident().tags;
    const auto* data = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return data ? data->tags : none;
}

bool Entity::set_projectile_tags(EntityTags tags) {
    if (!matches_kind()) return false;
    if (undead_family()) {
        undead().loadout.set_tags(std::move(tags));
        return true;
    }
    if (directional_projectile()) {
        fireball().tags = std::move(tags);
        return true;
    }
    if (kind == EntityKind::trident) {
        trident().tags = std::move(tags);
        return true;
    }
    if (!has_separate_tag_slot(kind)) return false;
    if (tags == projectile_tags()) return true;
    if (tags.values().empty() && arrow_data().empty() && arrow_damage() == 2.0 && saved_stack() == ItemStack{} &&
        !std::signbit(saved_last_dy()) && !std::signbit(saved_yaw())) {
        extra_.reset();
    } else {
        extra_ = std::make_shared<Extra>(Extra::Retained{
            saved_stack(), saved_last_dy(), saved_yaw(), {}, std::move(tags), arrow_data(), arrow_damage()});
    }
    return true;
}

const contracts::ComponentPatch& Entity::arrow_data() const noexcept {
    static const contracts::ComponentPatch none;
    const auto* kept = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return kept ? kept->arrow_data : none;
}

bool Entity::set_arrow_data(contracts::ComponentPatch data) {
    if (!matches_kind() || kind != EntityKind::arrow || !detached_data(arrow(), data)) return false;
    extra_ = std::make_shared<Extra>(Extra::Retained{
        saved_stack(), saved_last_dy(), saved_yaw(), {}, projectile_tags(), std::move(data), arrow_damage()});
    return true;
}

double Entity::arrow_damage() const noexcept {
    const auto* kept = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return kept ? kept->arrow_damage : 2.0;
}

bool Entity::set_arrow_damage(double damage) {
    if (kind != EntityKind::arrow || !matches_kind() || !arrow().shot || (!arrow().shot->mob && !arrow().shot->ownerless) ||
        !(damage >= 0.0 && damage <= 1024.0) || std::signbit(damage)) return false;
    if (damage != arrow_damage()) {
        extra_ = std::make_shared<Extra>(Extra::Retained{
            saved_stack(), saved_last_dy(), saved_yaw(), {}, projectile_tags(), arrow_data(), damage});
    }
    return true;
}

void Entity::fade_arrow() {
    auto& shot = *arrow().shot;
    const auto& patch = shot.projectile.components;
    if (shot.has_origin && (!shot.ownerless || shot.copies_data) && PlayerArrow::has_data(patch)) {
        auto data = contracts::ComponentPatch::make(772, {patch.added().front()}, {}, {});
        extra_ = std::make_shared<Extra>(Extra::Retained{
            saved_stack(), saved_last_dy(), saved_yaw(), {}, projectile_tags(), std::move(data), arrow_damage()});
    }
    shot.copies_data = false;
    shot.projectile = {};
}

const ItemStack& Entity::saved_stack() const {
    static const ItemStack empty;
    if (kind == EntityKind::item) return item().stack;
    const auto* inactive = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return inactive ? inactive->stack : empty;
}

double Entity::saved_last_dy() const {
    if (kind == EntityKind::boat) return boat().last_dy;
    const auto* inactive = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return inactive ? inactive->last_dy : 0.0;
}

float Entity::saved_yaw() const {
    if (kind == EntityKind::minecart) return minecart().yaw;
    if (kind == EntityKind::boat) return boat().yaw;
    const auto* inactive = extra_ ? std::get_if<Extra::Retained>(&extra_->value) : nullptr;
    return inactive ? inactive->yaw : 0.0f;
}

Entity::Entity(const Entity&) = default;
Entity::Entity(Entity&&) noexcept = default;
Entity& Entity::operator=(const Entity&) = default;
Entity& Entity::operator=(Entity&&) noexcept = default;
Entity::~Entity() = default;

bool Entity::operator==(const Entity& b) const {
    if (static_cast<const EntityHeader&>(*this) != static_cast<const EntityHeader&>(b)) return false;
    if (!matches_kind() || !b.matches_kind()) return payload_ == b.payload_;
    return entity_descriptor(kind)->equal_payload(*this, b)
        && ((!extra_ && !b.extra_) || (saved_stack() == b.saved_stack() && projectile_tags() == b.projectile_tags() &&
                                        arrow_data() == b.arrow_data() && arrow_damage() == b.arrow_damage() &&
                                        Extra::creature(*this) == Extra::creature(b) &&
                                        saved_attributes() == b.saved_attributes() && raised_health() == b.raised_health() &&
                                        ((!leash() && !b.leash()) || (leash() && b.leash() && *leash() == *b.leash()))));
}

EntityFields Entity::fields() const {
    if (!matches_kind()) throw std::invalid_argument("entity payload kind");
    EntityFields f;
    if (const auto* link = leash()) f.leash = *link;
    f.attributes = saved_attributes();
    f.raised_health = raised_health();
    f.stack = saved_stack();
    if (has_separate_tag_slot(kind)) f.projectile_tags = projectile_tags();
    if (kind == EntityKind::arrow) {
        f.arrow_data = arrow_data();
        f.arrow_damage = arrow_damage();
    }
    f.animal_attacker = animal_attacker();
    f.animal_profile = animal_effect_profile();
    f.animal_traits = animal_traits();
    f.animal_name = animal_display();
    f.roam = ground_roam();
    f.last_dy = saved_last_dy();
    f.yaw = saved_yaw();
    switch (kind) {
    case EntityKind::item:
        f.age = item().age;
        f.health = item().health;
        f.fire = item().fire;
        f.pickup_delay = item().pickup_delay;
        f.item_rotation = item().rotation;
        f.command_summon = item().command_summon;
        f.item_portal = item().portal;
        f.item_no_gravity = item().no_gravity;
        f.item_owner = item_owner();
        f.item_thrower = item_thrower();
        break;
    case EntityKind::experience_orb:
        f.experience = orb().experience;
        f.orbs = orb().orbs;
        f.age = orb().age;
        f.health = orb().health;
        break;
    case EntityKind::falling_block:
        f.carried = falling().carried;
        f.fall_time = falling().fall_time;
        f.cancel_drop = falling().cancel_drop;
        f.drop_item = falling().drop_item;
        break;
    case EntityKind::primed_tnt: f.fuse = tnt().fuse, f.lit_by = tnt().lit_by; break;
    case EntityKind::arrow:
        f.in_ground = arrow().in_ground;
        f.life = arrow().life;
        f.fire = arrow().fire;
        f.player_arrow = arrow().shot;
        f.spectral_duration = arrow().spectral_duration;
        break;
    case EntityKind::snowball:
        f.player_snowball = snowball().thrown;
        f.throwable_mob = snowball().caster;
        break;
    case EntityKind::egg: f.player_egg = egg().thrown; break;
    case EntityKind::husk:
    case EntityKind::zombie: case EntityKind::drowned:
        f.zombie = zombie();
        f.zombie->loadout.set_tags({});
        f.drowned = kind == EntityKind::drowned;
        f.husk = kind == EntityKind::husk;
        f.splash_effects = animal_effects();
        break;
    case EntityKind::zombie_villager:
        f.zombie = zombie();
        f.zombie->loadout.set_tags({});
        f.infected = contracts::get<ZombieVillagerPayload>(payload_).resident;
        f.splash_effects = animal_effects();
        break;
    case EntityKind::zombified_piglin:
        f.zombie = zombie();
        f.zombie->loadout.set_tags({});
        f.piglin = piglin();
        f.splash_effects = animal_effects();
        break;
    case EntityKind::trident: f.trident = trident(); break;
    case EntityKind::cod: case EntityKind::salmon: case EntityKind::tropical_fish: case EntityKind::pufferfish:
        f.fish = fish();
        f.fish_type = fish_species(kind);
        f.splash_effects = animal_effects();
        break;
    case EntityKind::fishing_bobber: f.fishing = fishing(); break;
    case EntityKind::area_effect_cloud: f.area_cloud = area_cloud(); break;
    case EntityKind::eye_of_ender: f.eye = eye(); f.fire = eye().fire; break;
    case EntityKind::ominous_item_spawner: f.ominous_item = ominous_item(); f.fire = ominous_item().fire; break;
    case EntityKind::evoker_fangs: f.fangs = fangs(); f.fire = fangs().fire; break;
    case EntityKind::interaction: case EntityKind::marker: case EntityKind::item_display:
    case EntityKind::block_display: case EntityKind::text_display:
        f.exhibit = exhibit(); f.fire = exhibit().fire; break;
    case EntityKind::item_frame: case EntityKind::glow_item_frame: case EntityKind::painting:
        f.hanging = wall(); f.fire = wall().fire; break;
    case EntityKind::silverfish: case EntityKind::iron_golem: case EntityKind::enderman:
    case EntityKind::warden: case EntityKind::blaze: case EntityKind::ghast:
    case EntityKind::horse: case EntityKind::armor_stand: case EntityKind::camel:
    case EntityKind::allay: case EntityKind::hoglin: case EntityKind::piglin:
    case EntityKind::piglin_brute: case EntityKind::zoglin: case EntityKind::strider:
    case EntityKind::donkey: case EntityKind::mule: case EntityKind::skeleton_horse:
    case EntityKind::zombie_horse: case EntityKind::llama: case EntityKind::trader_llama:
    case EntityKind::happy_ghast:
    case EntityKind::giant: case EntityKind::creaking:
    case EntityKind::bat: case EntityKind::parrot: case EntityKind::wolf:
    case EntityKind::ocelot: case EntityKind::turtle: case EntityKind::squid:
    case EntityKind::glow_squid: case EntityKind::dolphin: case EntityKind::axolotl:
    case EntityKind::frog: case EntityKind::tadpole: case EntityKind::bee:
    case EntityKind::armadillo: case EntityKind::goat: case EntityKind::panda:
    case EntityKind::fox: case EntityKind::rabbit: case EntityKind::polar_bear:
    case EntityKind::mooshroom: case EntityKind::sniffer: case EntityKind::wandering_trader:
    case EntityKind::wither: case EntityKind::snow_golem: case EntityKind::shulker:
    case EntityKind::guardian: case EntityKind::elder_guardian: case EntityKind::phantom:
    case EntityKind::pillager: case EntityKind::vindicator: case EntityKind::evoker:
    case EntityKind::ravager: case EntityKind::vex: case EntityKind::illusioner:
    case EntityKind::villager: case EntityKind::witch: case EntityKind::cat: case EntityKind::breeze:
    case EntityKind::slime: case EntityKind::magma_cube:
        f.mob = mob();
        f.mob_type = kind;
        f.splash_effects = animal_effects();
        break;
    case EntityKind::spider: case EntityKind::cave_spider:
        f.spider = spider();
        f.spider_type = kind;
        f.splash_effects = animal_effects();
        break;
    case EntityKind::creeper:
        f.creeper = creeper();
        f.splash_effects = animal_effects();
        break;
    case EntityKind::wind_charge: case EntityKind::breeze_wind_charge: case EntityKind::llama_spit:
    case EntityKind::wither_skull: case EntityKind::shulker_bullet:
    case EntityKind::dragon_fireball: case EntityKind::small_fireball: case EntityKind::fireball:
        f.fireball = fireball();
        break;
    case EntityKind::ender_dragon: f.dragon = contracts::get<DragonRecord>(payload_); break;
    case EntityKind::end_crystal: f.crystal = crystal(); break;
    case EntityKind::lightning_bolt: f.lightning = lightning(); break;
    case EntityKind::wither_skeleton:
    case EntityKind::skeleton: case EntityKind::stray: case EntityKind::bogged:
        f.skeleton = skeleton();
        f.skeleton->loadout.set_tags({});
        f.skeleton_type = skeleton_species(kind);
        f.splash_effects = animal_effects();
        break;
    case EntityKind::firework_rocket: f.rocket = rocket(); break;
    case EntityKind::endermite:
        f.endermite = endermite();
        f.splash_effects = animal_effects();
        break;
    case EntityKind::ender_pearl:
        f.player_pearl = ender_pearl().thrown;
        f.in_water = ender_pearl().in_water;
        f.pearl_ticket_delay = ender_pearl().ticket_delay;
        break;
    case EntityKind::splash:
        f.player_splash = splash().thrown;
        f.throwable_mob = splash().mob_owner();
        f.splash_lingering = splash().lingering;
        f.in_water = splash().in_water;
        break;
    case EntityKind::experience_bottle:
        f.player_bottle = experience_bottle().thrown;
        f.in_water = experience_bottle().in_water;
        break;
    case EntityKind::minecart:
        f.in_water = minecart().in_water;
        f.flipped = minecart().flipped;
        f.cart_pitch = minecart().pitch;
        f.cart_input = minecart().input;
        f.ride = minecart().ride.read();
        f.cart = minecart().load;
        break;
    case EntityKind::boat:
        f.variant = boat().variant;
        f.status = boat().status;
        f.cart = boat().load;
        f.hull = boat().fittings;
        f.ride = boat().ride.read();
        break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep: case EntityKind::pig:
        f.animal = animal();
        if (animal().injury.active()) f.animal_effects = animal_effects();
        else f.splash_effects = animal_effects();
        f.animal_fractions = animal_fractions();
        break;
    }
    return f;
}

bool Entity::restore_fields(EntityKind k, const EntityFields& f) {
    if (!entity_descriptor(k) || !f.item_rotation.finite() || (k != EntityKind::item && f.item_rotation.bits())) return false;
    if (k != EntityKind::arrow && f.spectral_duration != 200) return false;
    if (k != EntityKind::minecart && std::bit_cast<std::uint32_t>(f.cart_pitch)) return false;
    Entity next(k);
    // The attributes come first: a payload can hold the health that they allow.
    // A limit without a base of its own is checked with the whole entity.
    if (!f.attributes.empty() && !next.set_saved_attributes(f.attributes)) return false;
    const auto raised = f.attributes.find(contracts::AttributeKey::max_health) ?
        static_cast<float>(f.attributes.value(contracts::AttributeKey::max_health, 1024.)) : 0.f;
    switch (k) {
    case EntityKind::item:
        if (!f.item_portal.valid() || !next.set_item_owner(f.item_owner) || !next.set_item_thrower(f.item_thrower))
            return false;
        next.item() = {f.stack, f.age, f.health, f.fire, f.pickup_delay, f.item_rotation, f.command_summon};
        next.item().portal = f.item_portal;
        next.item().no_gravity = f.item_no_gravity;
        break;
    case EntityKind::experience_orb: next.orb() = {f.experience, f.orbs, f.age, f.health}; break;
    case EntityKind::falling_block: next.falling() = {f.carried, f.fall_time, f.cancel_drop, f.drop_item}; break;
    case EntityKind::primed_tnt: next.tnt() = {f.fuse, f.lit_by}; break;
    case EntityKind::arrow:
        next.arrow() = {f.in_ground, f.life, f.fire, f.spectral_duration, f.player_arrow};
        if ((f.player_arrow || f.spectral_duration != 200) && entity_payload_fault(next)) return false;
        break;
    case EntityKind::snowball:
        next.snowball().thrown = f.player_snowball;
        next.snowball().caster = f.throwable_mob;
        if ((f.player_snowball || f.throwable_mob != entity::Uuid{}) && entity_payload_fault(next)) return false;
        break;
    case EntityKind::cod: case EntityKind::salmon: case EntityKind::tropical_fish: case EntityKind::pufferfish:
        if (!f.fish || f.fish_type != fish_species(k) || !sound_body(*f.fish, raised, [&](const auto& m) { return m.valid(f.fish_type); }) ||
            f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.fish() = *f.fish;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        break;
    case EntityKind::fishing_bobber:
        if (!f.fishing || !f.fishing->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.fishing() = *f.fishing;
        break;
    case EntityKind::interaction: case EntityKind::marker: case EntityKind::item_display:
    case EntityKind::block_display: case EntityKind::text_display:
        if (!f.exhibit || !f.exhibit->valid(k) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.exhibit() = *f.exhibit;
        break;
    case EntityKind::item_frame: case EntityKind::glow_item_frame: case EntityKind::painting:
        if (!f.hanging || !f.hanging->valid(k) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.wall() = *f.hanging;
        break;
    case EntityKind::evoker_fangs:
        if (!f.fangs || !f.fangs->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.fangs() = *f.fangs;
        break;
    case EntityKind::eye_of_ender:
        if (!f.eye || !f.eye->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.eye() = *f.eye;
        break;

    case EntityKind::ominous_item_spawner:
        if (!f.ominous_item || !f.ominous_item->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.ominous_item() = *f.ominous_item;
        break;
    case EntityKind::area_effect_cloud:
        if (!f.area_cloud || !f.area_cloud->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.area_cloud() = *f.area_cloud;
        break;
    case EntityKind::silverfish: case EntityKind::iron_golem: case EntityKind::enderman:
    case EntityKind::warden: case EntityKind::blaze: case EntityKind::ghast:
    case EntityKind::horse: case EntityKind::armor_stand: case EntityKind::camel:
    case EntityKind::allay: case EntityKind::hoglin: case EntityKind::piglin:
    case EntityKind::piglin_brute: case EntityKind::zoglin: case EntityKind::strider:
    case EntityKind::donkey: case EntityKind::mule: case EntityKind::skeleton_horse:
    case EntityKind::zombie_horse: case EntityKind::llama: case EntityKind::trader_llama:
    case EntityKind::happy_ghast:
    case EntityKind::giant: case EntityKind::creaking:
    case EntityKind::bat: case EntityKind::parrot: case EntityKind::wolf:
    case EntityKind::ocelot: case EntityKind::turtle: case EntityKind::squid:
    case EntityKind::glow_squid: case EntityKind::dolphin: case EntityKind::axolotl:
    case EntityKind::frog: case EntityKind::tadpole: case EntityKind::bee:
    case EntityKind::armadillo: case EntityKind::goat: case EntityKind::panda:
    case EntityKind::fox: case EntityKind::rabbit: case EntityKind::polar_bear:
    case EntityKind::mooshroom: case EntityKind::sniffer: case EntityKind::wandering_trader:
    case EntityKind::wither: case EntityKind::snow_golem: case EntityKind::shulker:
    case EntityKind::guardian: case EntityKind::elder_guardian: case EntityKind::phantom:
    case EntityKind::pillager: case EntityKind::vindicator: case EntityKind::evoker:
    case EntityKind::ravager: case EntityKind::vex: case EntityKind::illusioner:
    case EntityKind::villager: case EntityKind::witch: case EntityKind::cat: case EntityKind::breeze:
    case EntityKind::slime: case EntityKind::magma_cube:
        if (f.mob_type != k || !f.mob || !sound_body(*f.mob, raised, [&](const auto& m) { return m.valid(k); }) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.mob() = *f.mob;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        break;
    case EntityKind::spider: case EntityKind::cave_spider:
        if (f.spider_type != k || !f.spider || !sound_body(*f.spider, raised, [&](const auto& m) { return m.valid(k); }) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.spider() = *f.spider;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        break;
    case EntityKind::creeper:
        if (!f.creeper || !sound_body(*f.creeper, raised, [](const auto& m) { return m.valid(); }) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.creeper() = *f.creeper;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        break;
    case EntityKind::wind_charge: case EntityKind::breeze_wind_charge: case EntityKind::llama_spit:
    case EntityKind::wither_skull: case EntityKind::shulker_bullet:
    case EntityKind::dragon_fireball: case EntityKind::small_fireball: case EntityKind::fireball:
        if (!f.fireball || !f.fireball->valid(k) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.fireball() = *f.fireball;
        break;
    case EntityKind::ender_dragon:
        if (!f.dragon || !f.dragon->read().valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        contracts::get<DragonRecord>(next.payload_) = *f.dragon;
        break;
    case EntityKind::end_crystal:
        if (!f.crystal || !f.crystal->valid() || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.crystal() = *f.crystal;
        break;
    case EntityKind::lightning_bolt:
        if (!f.lightning || f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.lightning() = *f.lightning;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::trident:
        if (!f.trident || f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.trident() = *f.trident;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::firework_rocket:
        if (!f.rocket || f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.rocket() = *f.rocket;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::wither_skeleton:
    case EntityKind::skeleton: case EntityKind::stray: case EntityKind::bogged:
        if (!f.skeleton || f.skeleton_type != skeleton_species(k) || f.stack != ItemStack{} ||
            std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.skeleton() = *f.skeleton;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::husk:
    case EntityKind::zombie_villager:
    case EntityKind::zombie: case EntityKind::drowned: case EntityKind::zombified_piglin:
        if (!f.zombie || f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.zombie() = *f.zombie;
        if (!next.set_splash_effects(f.splash_effects)) return false;
        if (k == EntityKind::zombie_villager) {
            if (!f.infected) return false;
            next.edit_resident() = f.infected->read();
        }
        if (k == EntityKind::zombified_piglin) {
            if (!f.piglin) return false;
            next.piglin() = *f.piglin;
        }
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::endermite:
        if (!f.endermite || f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.endermite() = *f.endermite;
        if (!next.set_splash_effects(f.splash_effects) || entity_payload_fault(next)) return false;
        break;
    case EntityKind::ender_pearl:
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.ender_pearl().thrown = f.player_pearl;
        next.ender_pearl().in_water = f.in_water;
        next.ender_pearl().ticket_delay = f.pearl_ticket_delay;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::splash:
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.splash().thrown = f.player_splash;
        next.splash().set_mob_owner(f.throwable_mob);
        next.splash().lingering = f.splash_lingering;
        next.splash().in_water = f.in_water;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::experience_bottle:
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.experience_bottle().thrown = f.player_bottle;
        next.experience_bottle().in_water = f.in_water;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::egg:
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.egg().thrown = f.player_egg;
        if (entity_payload_fault(next)) return false;
        break;
    case EntityKind::minecart:
        if (f.cart && !f.cart->valid()) return false;
        if (!std::isfinite(f.cart_pitch) || std::abs(f.cart_pitch) > 90.f) return false;
        next.minecart() = {f.in_water, f.yaw, f.flipped, f.cart, f.cart_pitch};
        if (f.ride.active()) next.minecart().ride.edit() = f.ride;
        next.minecart().input = f.cart_input;
        if (!next.minecart().valid_seat()) return false;
        break;
    case EntityKind::boat:
        if ((f.cart && (!f.cart->valid() || (f.cart.type() != CartType::chest && f.cart.type() != CartType::passenger))) ||
            !f.ride.valid(f.cart.type() == CartType::chest)) return false;
        next.boat() = {f.variant, f.status, f.last_dy, f.yaw, f.hull, f.cart};
        if (f.ride.active()) next.boat().ride.edit() = f.ride;
        break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep: case EntityKind::pig:
        if (!f.animal || !valid_animal_record(*this, k, *f.animal, f.animal_traits)) return false;
        // These records have no legacy encodings with inactive metadata.
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.animal() = *f.animal;
        if (!next.set_animal_extra(f.animal_fractions, f.animal_effects)) return false;
        if (!f.splash_effects.empty() &&
            (next.animal().injury.active() || !next.set_splash_effects(f.splash_effects))) return false;
        break;
    }
    if (f.animal_traits.present() && !next.set_animal_traits(f.animal_traits)) return false;
    if (const auto& d = f.animal_name; d.present() && !next.set_animal_name(d.text, d.visible, d.persistent)) return false;
    if (f.roam) {
        next.tick_count = tick_count;
        if (!next.set_ground_roam(f.roam)) return false;
    }
    if (f.animal_profile.present()) {
        next.tick_count = tick_count;
        if (!next.set_animal_effect_profile(f.animal_profile)) return false;
    }
    if (f.animal_attacker.present()) {
        next.tick_count = tick_count;
        if (!next.set_animal_attacker(f.animal_attacker)) return false;
    }
    // An inactive stack with actual contents or a nonzero foreign field
    // cannot be represented by this kind. Reject it before discarding data.
    if (!f.arrow_data.empty() && !next.set_arrow_data(f.arrow_data)) return false;
    if (f.arrow_damage != 2.0 && !next.set_arrow_damage(f.arrow_damage)) return false;
    if (!f.projectile_tags.values().empty() &&
        (!has_separate_tag_slot(k) || !next.set_projectile_tags(f.projectile_tags))) return false;
    if (f.leash && ((uuid != entity::Uuid{} && uuid == f.leash->holder) || !next.set_leash(f.leash))) return false;
    if (f.raised_health != 0.f && !next.set_raised_health(f.raised_health)) return false;
    auto projected = next.fields();
    if (f.stack.empty()) projected.stack = f.stack;
    if (projected != f) return false;
    if ((k != EntityKind::item && f.stack != ItemStack{}) ||
        (k != EntityKind::boat && std::signbit(f.last_dy)) ||
        (k != EntityKind::minecart && k != EntityKind::boat && std::signbit(f.yaw))) {
        next.extra_ = std::make_shared<Extra>(Extra::Retained{
            k == EntityKind::item ? ItemStack{} : f.stack,
            k == EntityKind::boat ? 0.0 : f.last_dy,
            k == EntityKind::minecart || k == EntityKind::boat ? 0.0f : f.yaw, f.item_owner, f.projectile_tags, f.arrow_data, f.arrow_damage, f.item_thrower}, f.leash, f.attributes, f.raised_health);
    }
    kind = k;
    payload_ = std::move(next.payload_);
    extra_ = std::move(next.extra_);
    return true;
}

bool UndeadProfile::valid() const noexcept {
    if ((follow_bonus && !std::isfinite(*follow_bonus)) ||
        (knockback_bonus && !(*knockback_bonus >= 0. && *knockback_bonus <= 1.)) ||
        (reinforcements && !(*reinforcements >= 0. && *reinforcements <= 1.))) return false;
    std::int32_t protocol{};
    for (std::size_t i = 0; i < equipment.size(); ++i) {
        const float chance = drop_chances[i];
        if (!(chance >= 0 && chance <= 2) || std::signbit(chance)) return false;
        const auto& item = equipment[i];
        if (item == ItemStack{}) continue;
        if (!items::valid(item.item) || item.empty() || item.count > items::most_held(item) ||
            !items::valid_damage(item)) return false;
        if (!item.components.empty()) {
            const auto release = item.components.protocol();
            if ((release != 769 && release != 772) || (protocol && release != protocol)) return false;
            protocol = release;
        }
    }
    return true;
}

bool UndeadProfile::compatible(std::int32_t protocol) const noexcept {
    return std::ranges::all_of(equipment, [protocol](const ItemStack& item) {
        return item.components.empty() || item.components.protocol() == protocol;
    });
}

bool UndeadProfile::operator==(const UndeadProfile& o) const noexcept {
    const auto same = [](std::optional<double> a, std::optional<double> b) {
        return a.has_value() == b.has_value() && (!a || std::bit_cast<std::uint64_t>(*a) == std::bit_cast<std::uint64_t>(*b));
    };
    return equipment == o.equipment && drop_chances == o.drop_chances && same(follow_bonus, o.follow_bonus) &&
           same(knockback_bonus, o.knockback_bonus) && same(reinforcements, o.reinforcements);
}

struct UndeadLoadout::State {
    UndeadProfile profile;
    std::uint64_t arrival;
    bool equipped;
    EntityTags labels;
};

const EntityTags& UndeadLoadout::tags() const noexcept {
    static const EntityTags none;
    return state_ ? state_->labels : none;
}

void UndeadLoadout::set_tags(EntityTags value) {
    if (value == tags()) return;
    if (value.values().empty() && !present() && !arrival()) state_.reset();
    else state_ = std::make_shared<const State>(get(), arrival(), present(), std::move(value));
}

bool UndeadLoadout::present() const noexcept {
    return state_ && state_->equipped;
}

const UndeadProfile& UndeadLoadout::get() const noexcept {
    static const UndeadProfile empty;
    return state_ ? state_->profile : empty;
}

std::uint64_t UndeadLoadout::arrival() const noexcept {
    return state_ ? state_->arrival : 0;
}

void UndeadLoadout::set_arrival(std::uint64_t value) {
    if (value == arrival()) return;
    if (!value && !present() && tags().values().empty()) state_.reset();
    else state_ = std::make_shared<const State>(get(), value, present(), tags());
}

bool UndeadLoadout::set(UndeadProfile profile) {
    if (!profile.valid()) return false;
    const bool equipped = profile != UndeadProfile{};
    if (!equipped && !arrival() && tags().values().empty()) state_.reset();
    else state_ = std::make_shared<const State>(std::move(profile), arrival(), equipped, tags());
    return true;
}

bool Entity::supports_trident(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::trident) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& patch = trident().projectile.components;
    return patch.empty() || patch.protocol() == bundle.protocol;
}

namespace {
FireworkRocketPayload::Launch inferred_launch(const FireworkRocketPayload& rocket, int protocol) noexcept {
    const bool fresh = rocket.owner == contracts::PlayerKey{} && !rocket.left_owner && !rocket.life;
    return {static_cast<std::int16_t>(protocol == 769 && !fresh ? -1 : 0), rocket.life > 0};
}
} // namespace

FireworkRocketPayload::Launch FireworkRocketPayload::flight(int protocol) const noexcept {
    return launch.value_or(inferred_launch(*this, protocol));
}

bool FireworkRocketPayload::needs_launch(int protocol, Launch value) const noexcept {
    return lifetime < 10 || life > lifetime || value != inferred_launch(*this, protocol);
}

void FireworkRocketPayload::set_flight(int protocol, Launch value) noexcept {
    if (needs_launch(protocol, value)) launch = value;
    else launch.reset();
}

bool CartData::valid() const {
    if (loot) {
        if (!capacity(type) || loot.table != DeferredLoot::Table::named ||
            !contracts::valid_storage_id(loot.key) || loot.key == DeferredLoot::bonus_name ||
            std::ranges::any_of(slots,[](const auto& item) { return item != ItemStack{}; })) return false;
    } else if (loot.seed || !loot.key.empty()) return false;
    const auto* drive = std::get_if<contracts::FurnaceCart>(&device);
    const auto* explosive = std::get_if<contracts::ExplosiveCart>(&device);
    if ((type == CartType::furnace) != bool(drive) || (drive && !drive->valid()) ||
        (type == CartType::tnt) != bool(explosive) || (explosive && !explosive->valid())) return false;
    const auto* program = std::get_if<contracts::CommandCart>(&device);
    if ((type == CartType::command) != bool(program) ||
        (program && (!program->valid() || !command_cell::valid_memory(*program->program)))) return false;
    if (type > CartType::command || (disabled && type != CartType::hopper) ||
        (type == CartType::spawner) != cage.has_value() || slots.size() != capacity(type) ||
        hurt > 10 || !std::isfinite(damage) || std::signbit(damage) ||
        (damage > 40.f && (!explosive || explosive->fuse < 0)) ||
        !AnimalName::valid_text(name)) return false;
    if (type == CartType::passenger && !reversed && !hurt && !damage && name.empty()) return false;
    if (cage) {
        // A newly summoned empty spawner has no target but still ticks.
        auto settings = *cage;
        if (!settings.extended() && settings.species == contracts::AnimalSpecies{})
            settings.species = contracts::AnimalSpecies::pig;
        if (!settings.valid()) return false;
    }
    int protocol = name.empty() ? 0 : name.protocol();
    for (const auto& item : slots) {
        if (item == ItemStack{}) continue;
        if (!items::valid(item.item) || item.empty() || item.count > items::most_held(item) ||
            !items::valid_damage(item)) return false;
        if (item.components.empty()) continue;
        const int release = item.components.protocol();
        if ((release != 769 && release != 772) || (protocol && protocol != release)) return false;
        protocol = release;
    }
    return true;
}

bool RiderList::valid(contracts::EntityId self) const noexcept {
    if (seats.size() > most) return false;
    for (auto it = seats.begin(); it != seats.end(); ++it) {
        if (!it->occupied() || (it->creature.value && (it->player != contracts::PlayerKey{} || it->creature == self))) return false;
        if (std::find(seats.begin(), it, *it) != it) return false;
    }
    return true;
}

void BoatRide::vacate(std::size_t seat) noexcept {
    if (!seat) {
        paddles = 0;
        strokes = {};
        seats[0] = seats[1];
    }
    seats[1] = {};
}

bool BoatRide::valid(bool chest) const noexcept {
    if (paddles > 3 || submerged > 60 || strokes[0] > 15 || strokes[1] > 15 ||
        (strokes[0] && !(paddles & 1)) || (strokes[1] && !(paddles & 2))) return false;
    if (paddles && seats[0].player == contracts::PlayerKey{}) return false;
    if (seats[1].occupied() && (chest || !seats[0].occupied() || seats[0] == seats[1])) return false;
    for (const auto& seat : seats)
        if (seat.creature.value && seat.player != contracts::PlayerKey{}) return false;
    return true;
}

ExhibitPayload& Entity::exhibit() {
    if (kind == EntityKind::interaction) return contracts::get<slot(EntityKind::interaction)>(payload_);
    if (kind == EntityKind::marker) return contracts::get<slot(EntityKind::marker)>(payload_);
    if (kind == EntityKind::item_display) return contracts::get<slot(EntityKind::item_display)>(payload_);
    if (kind == EntityKind::block_display) return contracts::get<slot(EntityKind::block_display)>(payload_);
    return contracts::get<slot(EntityKind::text_display)>(payload_);
}

const ExhibitPayload& Entity::exhibit() const {
    if (kind == EntityKind::interaction) return contracts::get<slot(EntityKind::interaction)>(payload_);
    if (kind == EntityKind::marker) return contracts::get<slot(EntityKind::marker)>(payload_);
    if (kind == EntityKind::item_display) return contracts::get<slot(EntityKind::item_display)>(payload_);
    if (kind == EntityKind::block_display) return contracts::get<slot(EntityKind::block_display)>(payload_);
    return contracts::get<slot(EntityKind::text_display)>(payload_);
}

HangingPayload& Entity::wall() {
    if (kind == EntityKind::item_frame) return contracts::get<slot(EntityKind::item_frame)>(payload_);
    if (kind == EntityKind::glow_item_frame) return contracts::get<slot(EntityKind::glow_item_frame)>(payload_);
    return contracts::get<slot(EntityKind::painting)>(payload_);
}

const HangingPayload& Entity::wall() const {
    if (kind == EntityKind::item_frame) return contracts::get<slot(EntityKind::item_frame)>(payload_);
    if (kind == EntityKind::glow_item_frame) return contracts::get<slot(EntityKind::glow_item_frame)>(payload_);
    return contracts::get<slot(EntityKind::painting)>(payload_);
}

bool Entity::supports_equipped(const contracts::VersionBundle& bundle) const noexcept {
    if (!equipped_kind(kind)) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) ||
        (kind == EntityKind::happy_ghast && bundle.protocol != 772)) return false;
    const auto& a = mob().equipped();
    if (bundle.protocol != 769 && a.cooled) return false;
    if (kind == EntityKind::wandering_trader && !resident().compatible(bundle.protocol)) return false;
    const auto accepts = [&](const contracts::ItemStack& stack) {
        if (stack.empty()) return stack == contracts::ItemStack{};
        return items::valid(stack.item) && stack.count <= items::most_held(stack) &&
               items::valid_damage(stack) &&
               (stack.components.empty() || stack.components.protocol() == bundle.protocol);
    };
    return std::ranges::all_of(a.profile.gear, accepts) &&
           std::ranges::all_of(a.profile.inventory, accepts);
}

bool Entity::supports_cart(const contracts::VersionBundle& bundle) const {
    if (kind != EntityKind::minecart && kind != EntityKind::boat) return true;
    if (!matches_kind()) return false;
    if (kind == EntityKind::minecart && (!minecart().valid_seat() ||
        (minecart().ride.read().active() && (!bundle.rules || bundle.rules->id != contracts::portal_rules)))) return false;
    if (kind == EntityKind::boat && (boat().extended() || boat().ride.read().active()) &&
        (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
         (bundle.protocol != 769 && bundle.protocol != 772) ||
         (boat().fittings.fresh_fire && bundle.protocol != 769))) return false;
    const auto& c = vehicle_load();
    if (!c) return true;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || !c->valid() ||
        (c->cage && !c->cage->fits(bundle.protocol)) ||
        (!c->name.empty() && c->name.protocol() != bundle.protocol)) return false;
    if (const auto* program = std::get_if<contracts::CommandCart>(&c->device);
        program && !command_cell::valid_memory(*program->program, bundle.protocol)) return false;
    for (const auto& stack : c->slots)
        if (!stack.components.empty() && stack.components.protocol() != bundle.protocol) return false;
    return true;
}

bool Entity::supports_exhibit(const contracts::VersionBundle& bundle) const noexcept {
    if (!exhibition()) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || !exhibit().valid(kind)) return false;
    const auto& d = exhibit().object;
    if ((d.text_protocol && d.text_protocol != bundle.protocol) || on_ground != bool(d.flags & contracts::Exhibit::grounded))
        return false;
    if (kind == EntityKind::block_display) {
        auto s = BlockState::decode(d.state);
        if (!s || s->is_unloaded()) return false;
    }
    const auto& item = d.item;
    return item.empty() || (items::valid(item.item) && items::valid_damage(item) && item.count <= items::most_held(item) &&
                            (item.components.empty() || item.components.protocol() == bundle.protocol));
}

bool Entity::supports_hanging(const contracts::VersionBundle& bundle) const noexcept {
    if (!hanging()) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || !wall().valid(kind)) return false;
    const auto& d = wall().object;
    const bool art = kind == EntityKind::painting;
    // Moving slime gives even a fixed frame its speed, which moves nothing
    // and stays (hanging_moves).
    const auto pushed = [](double v) { return v == 0. || v == 1. || v == -1.; };
    if ((art && d.variant == 14 && bundle.protocol == 769) ||
        !pushed(velocity.x) || !pushed(velocity.y) || !pushed(velocity.z) || position != d.center(art) || !contracts::within_border(position)) return false;
    const auto& item = d.item;
    return item.empty() || (items::valid(item.item) && items::valid_damage(item) &&
           item.count <= items::most_held(item) && (item.components.empty() || item.components.protocol() == bundle.protocol));
}

bool Entity::supports_eye(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::eye_of_ender) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& o = eye();
    const auto& item = o.item;
    return o.valid() && (item.empty() || (items::valid(item.item) && items::valid_damage(item) &&
        item.count <= items::most_held(item) && (item.components.empty() || item.components.protocol() == bundle.protocol)));
}
bool Entity::supports_ominous_item(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::ominous_item_spawner) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& o = ominous_item();
    const auto& item = o.item;
    return o.valid() && (item.empty() || (items::valid(item.item) && items::valid_damage(item) &&
        item.count <= items::most_held(item) && (item.components.empty() || item.components.protocol() == bundle.protocol)));
}

bool Entity::supports_fireball(const contracts::VersionBundle& bundle) const noexcept {
    if (!directional_projectile()) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& f = fireball();
    return f.valid(kind) && (f.item.components.empty() || f.item.components.protocol() == bundle.protocol);
}

bool Entity::supports_rocket(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::firework_rocket) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& r = rocket();
    if (r.attached && (r.angled || r.owner == contracts::PlayerKey{} || r.launch)) return false;
    if (r.launch && (r.owner != contracts::PlayerKey{} || r.launch->fire < (bundle.protocol == 769 ? -1 : 0) ||
                     !r.needs_launch(bundle.protocol, *r.launch))) return false;
    const auto& patch = r.projectile.components;
    return patch.empty() || patch.protocol() == bundle.protocol;
}

bool Entity::supports_skeleton(const contracts::VersionBundle& bundle) const noexcept {
    return !skeleton_family() ||
        (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
         (bundle.protocol == 769 || bundle.protocol == 772) &&
         (!skeleton().cooled || bundle.protocol == 769) && skeleton().loadout.get().compatible(bundle.protocol));
}

bool Entity::supports_fish(const contracts::VersionBundle& bundle) const noexcept {
    if (!fish_family()) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    if ((fish().fire < 0 || fish().zero_chances) && bundle.protocol != 769) return false;
    return kind != EntityKind::tropical_fish || bundle.protocol == 769 ||
           fish().variant == contracts::normalized_tropical_variant(fish().variant);
}

bool Entity::supports_zombie(const contracts::VersionBundle& bundle) const noexcept {
    return !zombie_family() ||
        (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
         (bundle.protocol == 769 || bundle.protocol == 772) &&
         (!zombie().cooled || bundle.protocol == 769) &&
         (!zombie().loadout.present() || zombie().loadout.get().compatible(bundle.protocol)));
}

bool Entity::supports_enderman(const contracts::VersionBundle& bundle) const {
    if (kind != EntityKind::enderman) return true;
    if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto held = mob().enderman.carried;
    if (held.is_air()) return held == BlockState{};
    const auto block = registry_equivalent(held);
    return block && registry::to_wire(bundle.schema.content_release, *block).has_value();
}

bool Entity::supports_endermite(const contracts::VersionBundle& bundle) const noexcept {
    return kind != EntityKind::endermite || (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
                                            (bundle.protocol == 769 || bundle.protocol == 772));
}

bool Entity::supports_snowball(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::snowball) return true;
    if (!matches_kind()) return false;
    const auto& shot = snowball().thrown;
    return !shot || (bundle.rules && bundle.rules->id == contracts::portal_rules && shot->supports(bundle.protocol));
}

bool Entity::supports_pearl(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::ender_pearl) return true;
    return matches_kind() && ender_pearl().thrown && bundle.rules && bundle.rules->id == contracts::portal_rules &&
           ender_pearl().thrown->supports(bundle.protocol);
}

bool Entity::supports_crossbow(const contracts::VersionBundle& bundle, std::uint64_t next_id) const noexcept {
    if (kind != EntityKind::arrow) return true;
    if (!matches_kind()) return false;
    const auto& shot = arrow().shot;
    if (!shot || (shot->weapon.empty() && !shot->ownerless)) return true;
    const auto matches = [&](const contracts::ComponentPatch& components) {
        return components.empty() || components.protocol() == bundle.protocol;
    };
    return bundle.rules && bundle.rules->id == contracts::portal_rules && (bundle.protocol == 769 || bundle.protocol == 772) &&
           (!shot->extinguished || bundle.protocol == 769) && matches(arrow_data()) &&
           matches(shot->weapon.components) && matches(shot->projectile.components) &&
           std::ranges::all_of(shot->pierced, [&](EntityId target) { return target.value < next_id; });
}

bool Entity::supports_splash(const contracts::VersionBundle& bundle) const noexcept {
    if (kind == EntityKind::area_effect_cloud && matches_kind() && area_cloud().lingering())
        return bundle.rules && bundle.rules->id == contracts::portal_rules &&
               area_cloud().potion.read().potion.components.protocol() == bundle.protocol;
    if (kind != EntityKind::splash) return true;
    return matches_kind() && splash().thrown && bundle.rules && bundle.rules->id == contracts::portal_rules &&
           splash().thrown->supports(bundle.protocol) &&
           (bundle.protocol != 769 || splash().lingering == (splash().thrown->projectile.item == items::lingering_potion));
}

bool Entity::supports_bottle(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::experience_bottle) return true;
    return matches_kind() && experience_bottle().thrown && bundle.rules && bundle.rules->id == contracts::portal_rules &&
           experience_bottle().thrown->supports(bundle.protocol);
}

bool Entity::supports_egg(const contracts::VersionBundle& bundle) const noexcept {
    if (kind != EntityKind::egg) return true;
    if (!matches_kind() || !egg().thrown || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return false;
    const auto& stack = egg().thrown->projectile;
    return (stack.empty() || throwable_egg(stack.item, bundle.protocol)) && egg().thrown->supports(bundle.protocol);
}

namespace {
// A summoned projectile can retain a damaged weapon as historical data.
// Its pickup stack must still fit the inventory without losing wear.
bool recoverable_ammunition(const contracts::ItemStack& stack) {
    if (!item_wear::fits(stack, stack.components.protocol())) return false;
    const auto raw = items::raw_damage(stack);
    return !raw || *raw <= items::max_damage(stack);
}
} // namespace

bool shoved_cart(const Entity& e, const contracts::VersionBundle& bundle) noexcept {
    constexpr double most = 1.0e100;
    return e.kind == EntityKind::minecart && bundle.rules && bundle.rules->id != contracts::portal_rules &&
           std::abs(e.velocity.x) <= most && std::abs(e.velocity.z) <= most && std::abs(e.velocity.y) <= max_entity_speed;
}

std::optional<std::string_view> entity_payload_fault(const Entity& e) {
    if (const auto& s = e.locator.read(); !s.valid(false) || (s.active() && !e.waypoint_source()))
        return "invalid locator";
    if (!e.labels.values().empty() && e.own_tag_slot()) return "command tags outside their slot";
    if (!e.aboard.read().valid(e.id)) return "invalid riders";
    if (e.extras.read().flags & ~EntityExtras::kept(e.kind)) return "flags outside their slot";
    if (!e.footsteps.valid() || (e.footsteps.active() && !e.undead_family() && !equipped_kind(e.kind)))
        return "invalid footstep state";
    if (!e.valid_transit() || (e.gateway_cell && e.kind == EntityKind::item &&
            e.matches_kind() && e.item().portal.active())) return "invalid gateway contact";
    if (!e.matches_kind()) return "entity state of another kind";
    if (const auto* link = e.leash(); link &&
        (!e.leash_body() || !link->valid() || (e.uuid != entity::Uuid{} && e.uuid == link->holder)))
        return "invalid leash";
    if (!e.saved_attributes().empty() && !e.living_body()) return "attributes on a lifeless entity";
    if (e.egg_visit.stage != EggVisit::Stage::none && (!e.zombie_family() || !e.egg_visit.valid())) return "a visit to turtle eggs out of range";
    if (!e.valid_raised_health(e.raised_health())) return "health above the limit";
    const auto raised = e.saved_attributes().find(contracts::AttributeKey::max_health) ? e.maximum_health() : 0.f;
    if (e.has_ground_body()) {
        const auto& m = e.hostile_mob();
        if (m.spawn_guard && (e.kind != EntityKind::skeleton_horse || m.spawn_guard > 50 ||
                              m.hurt_time || !m.health || e.mob().equipped().restored_hurt)) return "horse spawn guard";
    }
    if (e.undead_family()) {
        const auto& m = e.undead();
        if (m.spawn_guard && (e.kind != EntityKind::skeleton || m.spawn_guard > 50 ||
                              m.hurt_time || !m.health || m.restored_hurt)) return "archer spawn guard";
    }
    const bool living = animal_species(e.kind) || e.kind == EntityKind::endermite || e.undead_family() ||
                        e.fish_family() || e.has_ground_body();
    if (e.undead_family()) {
        const auto& body = e.undead();
        if (e.kind == EntityKind::zombie_villager && body.archived()) return "duplicate infected attributes";
        unsigned used{};
        for (const auto id : body.attributes) {
            if (id > body.attributes.size() || (id && (used & (1u | (1u << id)))) ||
                (e.skeleton_family() && id == 4)) return "undead attribute order";
            used |= 1u << id;
        }
    }
    if (const auto route = e.ground_roam(); route && (!e.ground_hunter() || !route->valid(e.tick_count) ||
                                                 (route->at_door() && !door_breaking_kind(e.kind))))
        return "invalid ground roam";
    if (e.contact.present() && (!living || !e.contact.valid(e.frozen_ticks)))
        return "invalid creature contact";
    if (e.frozen_ticks && !living)
        return "frozen ticks on unsupported entity";
    if (e.air != damage::max_air && !living)
        return "air on unsupported entity";
    if (e.animal_display().present() && !animal_species(e.kind) && e.kind != EntityKind::endermite &&
        !e.undead_family() && !e.has_ground_body() && !e.fish_family())
        return "name on nonliving entity";
    if (const auto traits = e.animal_traits(); traits.present() && !e.valid_animal_traits(traits))
        return "invalid animal traits";
    if (const auto profile = e.animal_effect_profile(); profile.present() && !e.valid_animal_effect_profile(profile))
        return "invalid animal effect profile";
    if (const auto source = e.animal_attacker(); source.present() && !valid_attacker(e, source))
        return "invalid animal attacker";
    switch (e.kind) {
    case EntityKind::item: {
        const auto& it = e.item();
        if (!items::valid(it.stack.item) || it.stack.count < 1 || it.stack.count > items::most_held(it.stack)
            || !items::valid_damage(it.stack) || it.pickup_delay > item_pickup_never)
            return "entity stack";
        if (!it.rotation.finite()) return "item rotation";
        if (!it.portal.valid() || (it.portal.active() && !valid_velocity(e.velocity))) return "item portal state";
        if (!valid_item_age(it.age)) return "entity age";
        // Both releases keep live drops with nonpositive Health. Damage, not
        // loading, performs the removal check. Both NBT counters are signed.
        if (it.health < -32768 || it.health > 32767) return "item health";
        if (it.fire < -32768 || it.fire > 32767) return "item fire";
        if (it.command_summon && (!valid_velocity(e.velocity) || it.stack.damage || !it.stack.components.empty()))
            return "invalid command item";
        break;
    }
    case EntityKind::falling_block: {
        const auto block = e.falling().carried;
        if (!BlockState::decode(block.raw()) || block.is_air() || block.is_unloaded()) return "falling block state";
        break;
    }
    case EntityKind::primed_tnt:
        if (e.tnt().fuse < -32768 || e.tnt().fuse > 32767) return "primed TNT fuse";
        break;
    case EntityKind::arrow: {
        const auto& a = e.arrow();
        if (!e.arrow_data().empty() && !detached_data(a, e.arrow_data())) return "invalid arrow data";
        if (e.arrow_damage() != 2.0 && (!a.shot || (!a.shot->mob && !a.shot->ownerless))) return "unexpected arrow damage";
        if (a.spectral_duration != 200 && (a.spectral_duration < effects::infinite || !a.shot || !a.shot->has_origin ||
            a.shot->projectile.item != items::spectral_arrow)) return "spectral arrow duration";
        if (const auto& shot = a.shot) {
            const auto& ammo = shot->projectile;
            const auto& weapon = shot->weapon;
            const auto valid = [](const ItemStack& stack, bool full_stack = false, bool uncollectable = false) {
                const auto limit = uncollectable ? contracts::max_stack_size : full_stack ? items::max_stack(stack) : 1;
                return stack.count && stack.count <= limit &&
                       items::valid(stack.item) && items::valid_damage(stack) &&
                       (stack.components.empty() || stack.components.protocol() == 769 || stack.components.protocol() == 772);
            };
            if (shot->extinguished && (!shot->has_origin || a.fire)) return "invalid extinguished arrow";
            if (shot->copies_data && (!shot->ownerless || !PlayerArrow::has_data(ammo.components)))
                return "invalid arrow data source";
            const bool impact = shot->last_impact != BlockState{};
            if (shot->mob) {
                const auto owner = shot->mob_owner();
                if (!shot->has_origin || owner == entity::Uuid{} || owner == e.uuid || !shot->pickup_disabled ||
                    shot->creative_only || shot->recorded_air ||
                    (weapon.item != items::bow && weapon.item != items::crossbow)) return "mob arrow";
            } else if (shot->ownerless) {
                if (!shot->has_origin || shot->owner != contracts::PlayerKey{} ||
                    (shot->pickup_disabled && shot->creative_only) || (shot->recorded_air && impact))
                    return "ownerless arrow";
                if (!shot->pickup_disabled && !shot->creative_only && ammo != ItemStack{} && !recoverable_ammunition(ammo))
                    return "unrecoverable arrow pickup";
            } else if (shot->owner == contracts::PlayerKey{} || shot->pickup_disabled || shot->recorded_air) {
                return "arrow owner";
            }
            if (shot->has_origin) {
                if (shot->ownerless && weapon == ItemStack{}) {
                    if (shot->power || shot->punch) return "weaponless arrow enchantments";
                } else if ((weapon.item != items::bow && weapon.item != items::crossbow) || !valid(weapon, true)) {
                    return "arrow weapon";
                }
                if (!shot->launched && (impact || (!shot->ownerless && (shot->left_owner || shot->shake)) ||
                                         (a.life && !a.in_ground)))
                    return "unlaunched arrow history";
                if (impact && (shot->last_impact.is_air() || shot->last_impact.is_unloaded() ||
                               !BlockState::decode(shot->last_impact.raw())))
                    return "arrow impact block state";
            } else if (shot->launched || impact || (weapon != ItemStack{} && weapon.item != items::crossbow)) {
                return "missing arrow origin";
            }
            if (weapon.item == items::crossbow) {
                if (!shot->has_origin && !valid(weapon)) return "crossbow weapon";
                if (ammo != ItemStack{} && (!valid(ammo) || ammo.item == items::firework_rocket ||
                    (ammo.item == items::arrow && ammo.components.empty()))) return "crossbow ammunition";
                if (shot->pierced.size() + shot->pierced_players.size() > (shot->piercing() ? shot->pierce : 0u) ||
                    (shot->pierce && (shot->has_origin ? impact : a.in_ground)))
                    return "crossbow piercing state";
                for (auto id : shot->pierced)
                    if (!id.value || id == e.id || std::ranges::count(shot->pierced, id) != 1) return "crossbow entity target";
                for (auto player : shot->pierced_players)
                    if (player == contracts::PlayerKey{} || std::ranges::count(shot->pierced_players, player) != 1)
                        return "crossbow player target";
            } else if (shot->pierce || !shot->pierced.empty() || !shot->pierced_players.empty()) {
                return "piercing without a crossbow";
            } else if (ammo != contracts::ItemStack{} &&
                ((shot->ownerless ? !valid(ammo, true, shot->pickup_disabled || shot->creative_only)
                                  : (ammo.count != 1 || ammo.damage != 0)) ||
                 (ammo.item != items::spectral_arrow && ammo.item != items::tipped_arrow &&
                  !(ammo.item == items::arrow && (!ammo.components.empty() || (shot->ownerless && ammo.count > 1)))) ||
                 (!ammo.components.empty() && ammo.components.protocol() != 769 && ammo.components.protocol() != 772)))
                return "arrow ammunition";
            if (shot->shake > 7 ||
                !(std::abs(shot->yaw) <= 360.f && std::abs(shot->pitch) <= 90.f)) return "player arrow state";
        }
        if (a.life < 0 || a.life > 32767 || a.fire < -32768 || a.fire > 32767) return "arrow state";
        break;
    }
    case EntityKind::boat: {
        const auto& b = e.boat();
        if (b.variant >= boat_types.size() || b.status > 5 || !std::isfinite(b.last_dy) || std::abs(b.last_dy) > 64.0 ||
            !std::isfinite(b.yaw) || !(std::abs(b.fittings.pitch) <= 90.f)) return "boat state";
        if (b.load && (!b.load->valid() || (!b.chest() && b.load.type() != CartType::passenger))) return "boat cargo";
        if (!b.ride.read().valid(b.chest())) return "boat seats";
        for (const auto& seat : b.ride.read().seats)
            if (seat.creature.value && seat.creature == e.id) return "boat cannot carry itself";
        break;
    }
    case EntityKind::experience_orb: {
        const auto& o = e.orb();
        // 1.21.4 saves an orb's health as 0.
        if (o.experience < -32768 || o.orbs < 1 || o.age < -32768 || o.age > 32767 || o.health < 0 || o.health > 32767)
            return "experience orb state";
        break;
    }
    case EntityKind::minecart:
        if (e.minecart().load && !e.minecart().load->valid()) return "minecart load";
        if (!e.minecart().valid_seat() || (e.id.value && e.minecart().ride.read().seats[0].creature == e.id))
            return "minecart seat";
        if (!std::isfinite(e.minecart().pitch) || std::abs(e.minecart().pitch) > 90.f) return "minecart pitch";
        if (!std::isfinite(e.minecart().yaw) || std::abs(e.minecart().yaw) >= 360.0f) return "minecart yaw";
        break;
    case EntityKind::cod: case EntityKind::salmon: case EntityKind::tropical_fish: case EntityKind::pufferfish:
        if (!sound_body(e.fish(), raised, [&](const auto& m) { return m.valid(fish_species(e.kind)); })) return "invalid fish fields";
        // Schools choose the oldest eligible member. References always
        // point down the insertion order, so cycles cannot be restored.
        if (const auto id = e.fish().activity.leader.value; id && id >= e.id.value)
            return "invalid fish leader";
        if (!valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid fish motion";
        break;
    case EntityKind::fishing_bobber:
        if (!e.seeded || !e.fishing().valid() || !valid_velocity(e.velocity) || e.fall_distance ||
            (e.fishing().target.value && e.fishing().target == e.id)) return "invalid fishing line";
        break;
    case EntityKind::interaction: case EntityKind::marker: case EntityKind::item_display:
    case EntityKind::block_display: case EntityKind::text_display:
        if (!e.exhibit().valid(e.kind)) return "invalid exhibit";
        break;
    case EntityKind::item_frame: case EntityKind::glow_item_frame: case EntityKind::painting:
        if (!e.wall().valid(e.kind)) return "invalid hanging decoration";
        break;
    case EntityKind::evoker_fangs:
        if (!e.fangs().valid()) return "invalid evoker fangs";
        break;
    case EntityKind::eye_of_ender:
        if (!e.eye().valid()) return "invalid eye of ender";
        break;
    case EntityKind::ominous_item_spawner:
        if (!e.ominous_item().valid()) return "invalid ominous item";
        break;
    case EntityKind::area_effect_cloud:
        if (!e.area_cloud().valid() || e.velocity != contracts::Vec3{} || e.fall_distance || e.on_ground)
            return "invalid area effect cloud";
        break;
    case EntityKind::silverfish: case EntityKind::iron_golem: case EntityKind::enderman:
    case EntityKind::warden: case EntityKind::blaze: case EntityKind::ghast:
    case EntityKind::horse: case EntityKind::armor_stand: case EntityKind::camel:
    case EntityKind::allay: case EntityKind::hoglin: case EntityKind::piglin:
    case EntityKind::piglin_brute: case EntityKind::zoglin: case EntityKind::strider:
    case EntityKind::donkey: case EntityKind::mule: case EntityKind::skeleton_horse:
    case EntityKind::zombie_horse: case EntityKind::llama: case EntityKind::trader_llama:
    case EntityKind::happy_ghast:
    case EntityKind::giant: case EntityKind::creaking:
    case EntityKind::bat: case EntityKind::parrot: case EntityKind::wolf:
    case EntityKind::ocelot: case EntityKind::turtle: case EntityKind::squid:
    case EntityKind::glow_squid: case EntityKind::dolphin: case EntityKind::axolotl:
    case EntityKind::frog: case EntityKind::tadpole: case EntityKind::bee:
    case EntityKind::armadillo: case EntityKind::goat: case EntityKind::panda:
    case EntityKind::fox: case EntityKind::rabbit: case EntityKind::polar_bear:
    case EntityKind::mooshroom: case EntityKind::sniffer: case EntityKind::wandering_trader:
    case EntityKind::wither: case EntityKind::snow_golem: case EntityKind::shulker:
    case EntityKind::guardian: case EntityKind::elder_guardian: case EntityKind::phantom:
    case EntityKind::pillager: case EntityKind::vindicator: case EntityKind::evoker:
    case EntityKind::ravager: case EntityKind::vex: case EntityKind::illusioner:
    case EntityKind::villager: case EntityKind::witch: case EntityKind::cat: case EntityKind::breeze:
    case EntityKind::slime: case EntityKind::magma_cube:
        if (e.slime_family() && e.mob().health > std::max(e.mob().slime.maximum(), raised) &&
            (e.tick_count || e.mob().hurt_time || e.mob().player_credit || e.mob().death_time))
            return "stale initial slime health";
        if (equine(e.kind) && e.mob().health > std::max(e.mob().equipped().profile.maximum(ground_species(e.kind)), raised) &&
            (e.tick_count || e.mob().hurt_time || e.mob().player_credit || e.mob().death_time))
            return "stale initial horse health";
        if (!sound_body(e.mob(), raised, [&](const auto& m) { return m.valid(e.kind); }) || (e.mob().victim != entity::Uuid{} && e.mob().victim == e.uuid) ||
            (e.jockey().value && e.jockey() == e.id) ||
            (llama_kind(e.kind) && e.mob().equipped().spit_delay && e.mob().equipped().spit_target == e.uuid))
            return "invalid ground mob fields";
        if (!valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid mob motion";
        break;
    case EntityKind::spider: case EntityKind::cave_spider:
        if (!sound_body(e.spider(), raised, [&](const auto& m) { return m.valid(e.kind); })) return "invalid spider fields";
        if (!valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid spider motion";
        break;
    case EntityKind::creeper:
        if (!sound_body(e.creeper(), raised, [](const auto& m) { return m.valid(); })) return "invalid creeper fields";
        if (!valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid creeper motion";
        break;
    case EntityKind::wind_charge: case EntityKind::breeze_wind_charge: case EntityKind::llama_spit:
    case EntityKind::wither_skull: case EntityKind::shulker_bullet:
    case EntityKind::dragon_fireball: case EntityKind::small_fireball: case EntityKind::fireball:
        if (!e.fireball().valid(e.kind) || !valid_velocity(e.velocity) || e.fall_distance ||
            (e.uuid != entity::Uuid{} && e.fireball().owner == e.uuid)) return "invalid fireball";
        break;
    case EntityKind::ender_dragon:
        if (!e.dragon().valid() || !valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid Ender dragon";
        break;
    case EntityKind::end_crystal:
        if (!e.crystal().valid() || !valid_velocity(e.velocity) || !std::isfinite(e.fall_distance) || e.fall_distance < 0)
            return "invalid End crystal";
        break;
    case EntityKind::lightning_bolt: {
        const auto& bolt = e.lightning();
        if (!(bolt.yaw >= 0 && bolt.yaw < 360) || std::signbit(bolt.yaw) || bolt.life < -9 || bolt.life > 2 ||
            bolt.flashes > 3 || (bolt.life == 2 && bolt.flashes) || (bolt.life < 0 && !bolt.flashes))
            return "lightning history";
        break;
    }
    case EntityKind::trident: {
        const auto& t = e.trident();
        const bool player = t.owner != contracts::PlayerKey{};
        const bool mob = t.mob_owner != entity::Uuid{};
        if (t.ownerless) {
            if (player || mob || t.returning) return "ownerless trident";
            if (t.pickup == 1 && !recoverable_ammunition(t.projectile)) return "unrecoverable trident pickup";
        } else if (player == mob || (mob && t.mob_owner == e.uuid)) return "trident owner";
        const auto count_limit = t.ownerless && t.pickup != 1 ? contracts::max_stack_size : items::max_stack(t.projectile);
        if (t.projectile.item != items::trident || !t.projectile.count ||
            t.projectile.count > count_limit || !items::valid_damage(t.projectile))
            return "trident item";
        const auto& patch = t.projectile.components;
        if (!patch.empty() && patch.protocol() != 769 && patch.protocol() != 772) return "trident components";
        if (t.pickup > 2 || (mob && t.pickup)) return "trident pickup";
        if (t.life < 0 || t.life > 32767 || t.fire < -32768 || t.fire > 32767 || t.shake > 7 ||
            t.embedded_ticks > 5 || (t.embedded_ticks && !t.in_ground))
            return "trident clock";
        if (!(std::abs(t.yaw) <= 720.f && std::abs(t.pitch) <= 90.f)) return "trident rotation";
        const bool hit = t.last_impact != BlockState{};
        if (hit && (t.last_impact.is_air() || t.last_impact.is_unloaded() || !BlockState::decode(t.last_impact.raw())))
            return "trident impact";
        if (!t.launched && (hit || (!t.ownerless && (t.left_owner || t.shake)) ||
                            t.returning || (t.life && !t.in_ground)))
            return "unlaunched trident history";
        if (t.returning && !t.dealt_damage) return "trident return";
        break;
    }
    case EntityKind::firework_rocket: {
        const auto& r = e.rocket();
        // A preloaded rocket retains the complete entry, including a count
        // above the ordinary inventory limit for this particular item.
        if (r.explosions > 256) return "firework explosion count";
        if (r.attached && (r.angled || r.owner == contracts::PlayerKey{} || r.launch)) return "firework attachment";
        if (r.projectile.item != items::firework_rocket || r.projectile.empty() ||
            r.projectile.count > contracts::max_stack_size || r.projectile.damage) return "firework item";
        const auto& patch = r.projectile.components;
        if (!patch.empty() && patch.protocol() != 769 && patch.protocol() != 772) return "firework components";
        if (r.life < 0 || r.life > 2571 || r.lifetime < 0 || r.lifetime > 2571 ||
            (!r.launch && (r.life > r.lifetime || r.lifetime < 10))) return "firework lifetime";
        if (r.launch && (r.owner != contracts::PlayerKey{} || r.launch->fire < -1)) return "firework launch";
        if (!(std::abs(r.yaw) <= 360.f && std::abs(r.pitch) <= 90.f)) return "firework rotation";
        break;
    }
    case EntityKind::wither_skeleton:
    case EntityKind::skeleton: case EntityKind::stray: case EntityKind::bogged: {
        const auto& s = e.skeleton();
        const auto maximum = std::max(e.own_health(), raised);
        if (!std::isfinite(s.yaw) || !std::isfinite(s.head_yaw) || !(std::abs(s.pitch) <= 90.f))
            return "skeleton rotation";
        if (!(s.health >= 0.f && s.health <= maximum) || std::signbit(s.health) ||
            s.hurt_time > 10 || s.death_time >= 20 || (s.death_time && s.health > 0.f) ||
            (s.restored_hurt && (s.restored_hurt > 10 || s.hurt_time || !s.health)))
            return "skeleton injury";
        if (s.player_credit > player_credit_ticks || (s.player_credit && !s.health)) return "skeleton player credit";
        if (s.sheared && e.kind != EntityKind::bogged) return "skeleton shearing";
        if (s.in_snow_time < -1 || s.conversion_time < -1 ||
            (e.kind != EntityKind::skeleton && (s.in_snow_time != -1 || s.conversion_time != -1)))
            return "skeleton snow clock";
        if (!s.activity.valid(maximum, s.protected_hit())) return "skeleton activity";
        const auto& profile = s.loadout.get();
        if (profile.reinforcements) return "skeleton reinforcements";
        if ((s.draw || s.shot_delay || s.sight_ticks) &&
            (s.no_ai || !s.health || !s.activity.hunting() || s.draw > 20 ||
             (s.draw && s.shot_delay) || s.sight_ticks > 20 || (s.sight_ticks && s.activity.unseen) ||
             (profile.equipment[0].item != items::bow && profile.equipment[1].item != items::bow)))
            return "skeleton ranged attack";
        break;
    }
    case EntityKind::husk:
    case EntityKind::zombie_villager:
    case EntityKind::zombie: case EntityKind::drowned: case EntityKind::zombified_piglin: {
        const auto& z = e.zombie();
        if (e.kind == EntityKind::zombie_villager) {
            if (!e.resident().valid(true) || (e.resident().cooled && z.activity.arrow_fire))
                return "zombie villager data";
            if (z.conversion_time != -1 || z.in_water_time != -1) return "zombie villager water clock";
        }
        if (e.kind == EntityKind::zombified_piglin) {
            if (!e.piglin().valid()) return "zombified piglin anger";
            if (z.in_water_time != -1 || z.conversion_time != -1) return "zombified piglin conversion clock";
        }
        if (e.kind == EntityKind::drowned && (z.in_water_time != -1 || z.conversion_time != -1))
            return "drowned conversion clock";
        if (!std::isfinite(z.yaw) || !std::isfinite(z.head_yaw) || !(std::abs(z.pitch) <= 90.f))
            return "zombie rotation";
        const auto maximum = std::max(20.f, raised);
        if (!(z.health >= 0.f && z.health <= maximum) || std::signbit(z.health) ||
            z.hurt_time > 10 || z.death_time >= 20 || (z.death_time && z.health > 0.f) ||
            (z.restored_hurt && (z.restored_hurt > 10 || z.hurt_time || !z.health)))
            return "zombie injury";
        if (z.player_credit > player_credit_ticks || (z.player_credit && !z.health)) return "zombie player credit";
        if (z.in_water_time < -1 || z.conversion_time < -1) return "zombie water clock";
        if (!z.activity.valid(maximum, z.hurt_time)) return "zombie activity";
        if ((z.throw_delay || z.sight_ticks) &&
            (e.kind != EntityKind::drowned || z.no_ai || !z.health || !z.activity.hunting() ||
             z.throw_delay > 40 || z.sight_ticks > 5 || (z.sight_ticks && z.activity.unseen) ||
             z.loadout.get().equipment[0].item != items::trident))
            return "drowned ranged attack";
        break;
    }
    case EntityKind::endermite: {
        const auto& m = e.endermite();
        if (m.player_credit > player_credit_ticks || (m.player_credit && !m.health)) return "endermite player credit";
        if (m.lifetime >= EndermitePayload::expires) return "endermite lifetime";
        if (!m.valid_traits(m.traits)) return "endermite traits";
        if (!std::isfinite(m.yaw) || !std::isfinite(m.head_yaw) || !(std::abs(m.pitch) <= 90.f))
            return "endermite rotation";
        const auto maximum = std::max(8.f, raised);
        if (!(m.health >= 0.f && m.health <= maximum) || std::signbit(m.health) ||
            m.hurt_time > 10 || m.death_time >= 20 || (m.death_time && m.health > 0.f))
            return "endermite injury";
        if (!m.activity.valid(maximum, m.hurt_time)) return "endermite activity";
        break;
    }
    case EntityKind::splash: {
        const auto& shot = e.splash().thrown;
        const auto mob = e.splash().mob_owner();
        if (!shot || !shot->valid_origin(mob, e.splash().lingering) || (mob != entity::Uuid{} && mob == e.uuid) ||
            !(std::abs(shot->yaw) <= 360.f && std::abs(shot->pitch) <= 90.f))
            return "player splash potion state";
        const auto& stack = shot->projectile;
        if ((stack.item != items::splash_potion && stack.item != items::lingering_potion) ||
            (!shot->ownerless && e.splash().lingering != (stack.item == items::lingering_potion)) ||
            (mob != entity::Uuid{} && (e.splash().lingering || stack.item == items::lingering_potion)) ||
            stack.count != 1 || stack.damage ||
            (!stack.components.empty() && stack.components.protocol() != 769 && stack.components.protocol() != 772))
            return "thrown splash potion item";
        break;
    }
    case EntityKind::ender_pearl:
    case EntityKind::experience_bottle: {
        const bool pearl = e.kind == EntityKind::ender_pearl;
        if (pearl && e.ender_pearl().ticket_delay > EnderPearlPayload::renew_after_entry)
            return "player pearl ticket";
        const auto& shot = pearl ? e.ender_pearl().thrown : e.experience_bottle().thrown;
        if (!shot || !shot->valid_origin() || (pearl && shot->ownerless && e.ender_pearl().ticket_delay) ||
            !(std::abs(shot->yaw) <= 360.f && std::abs(shot->pitch) <= 90.f))
            return pearl ? "player pearl state" : "player bottle state";
        const auto& stack = shot->projectile;
        if (stack == contracts::ItemStack{}) break;
        if (stack.item != (pearl ? items::ender_pearl : items::experience_bottle) ||
            stack.count != 1 || stack.damage || stack.components.empty() ||
            (stack.components.protocol() != 769 && stack.components.protocol() != 772))
            return pearl ? "thrown ender pearl item" : "thrown experience bottle item";
        break;
    }
    case EntityKind::egg: {
        const auto& thrown = e.egg().thrown;
        if (!thrown || !thrown->valid_origin() ||
            !(std::abs(thrown->yaw) <= 360.f && std::abs(thrown->pitch) <= 90.f)) return "player egg state";
        const auto& stack = thrown->projectile;
        if (stack == contracts::ItemStack{}) break;
        const bool plain = stack.item == items::egg;
        if (stack.count != 1 || stack.damage || !egg_item(stack.item) ||
            (plain && stack.components.empty()) ||
            (!stack.components.empty() && stack.components.protocol() != 772 &&
             !(plain && stack.components.protocol() == 769))) return "thrown egg item";
        break;
    }
    case EntityKind::snowball:
        if (const auto& ball = e.snowball().thrown) {
            const auto& stack = ball->projectile;
            if (stack != contracts::ItemStack{} &&
                (stack.item != items::snowball || stack.count != 1 || stack.damage || stack.components.empty() ||
                 (stack.components.protocol() != 769 && stack.components.protocol() != 772)))
                return "thrown snowball item";
            if (!ball->valid_origin(e.snowball().caster) ||
                !(std::abs(ball->yaw) <= 360.f && std::abs(ball->pitch) <= 90.f)) return "player snowball state";
        } else if (e.snowball().caster != entity::Uuid{}) return "missing snowball throw";
        break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep: case EntityKind::pig:
        if (!valid_animal_record(e, e.kind, e.animal(), e.animal_traits())) return "stationary animal state";
        if (!e.animal_fractions().valid(e.kind, e.animal().injury)) return "fractional animal health";
        break;
    }
    return std::nullopt;
}

} // namespace circuit::gameplay
