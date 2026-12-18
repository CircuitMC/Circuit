// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/world_types.hpp>
#include "cow_breeding.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/items.hpp>
#include <cmath>
#include <algorithm>
#include <bit>
#include <format>
#include <set>
#include <stdexcept>

namespace circuit::gameplay {
using contracts::ErrorCode;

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
    if (list != TickList::block || tick.block != BlockType::other || !bundle.rules || bundle.rules->id != contracts::portal_rules)
        return false;
    const auto block = registry::block_of(tick.registry_target);
    if (!block || registry::block(*block).default_state != tick.registry_target) return false;
    const auto name = registry::game_name(*block);
    if (registry::find_block(bundle.schema.content_release, name) != block) return false;
    const auto state = BlockState::registered(tick.registry_target);
    return block_ticks_scheduled(state) || detail::is_pointed_dripstone(state) || detail::is_cauldron(state)
        || (name.ends_with("eyeblossom") && detail::is_growing_plant(state));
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

contracts::Result<void> TicketSet::remove(std::uint32_t id) {
    if (tickets_.erase(id) == 0) return std::unexpected(ErrorCode::unknown_ticket);
    return {};
}

contracts::Result<void> check_game_rule(const contracts::VersionBundle& bundle, const contracts::SetGameRule& rule) {
    const auto* known = bundle.schema.game_rule(rule.name);
    if (!known || known->experimental) return std::unexpected(ErrorCode::invalid_argument);
    if (known->type == contracts::GameRuleType::boolean && rule.value != 0 && rule.value != 1)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto range = game_rule_range(rule.name);
    if (rule.value < range.min || rule.value > range.max) return std::unexpected(ErrorCode::out_of_bounds);
    return {};
}

GameRuleRange game_rule_range(std::string_view name) noexcept {
    if (name == "spawnChunkRadius") return {0, 32};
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

const LevelDump& WorldDump::level(contracts::DimensionId dimension) const {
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

LevelDump& WorldDump::level(contracts::DimensionId dimension) {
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
        return l.chunks.empty() && l.presences.empty() && !l.last_active && l.sequences.empty();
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
    return entity_kind_name(kind);
}

namespace {
std::string pos_text(BlockPos p) { return std::format("({},{},{})", p.x, p.y, p.z); }
std::string chunk_text(ChunkPos c) { return std::format("[{},{}]", c.x, c.z); }
std::string text(const LevelDump::Chunk& c) {
    return std::format("chunk {} gen={} status={} load={} simulation={} saved_at={} resumes={}", chunk_text(c.pos), c.generation,
                       static_cast<int>(c.level), c.load, c.simulation, c.saved_at, c.resumes);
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
    if (fields.command_summon) result += " command_summon";
    if (fields.item_no_gravity) result += " item_no_gravity";
    if (fields.item_portal.returning) result += " portal_return";
    if (fields.item_portal.nether_entry) result += " nether_entry=" + pos_text(*fields.item_portal.nether_entry);
    if (fields.item_portal.active())
        result += std::format(" portal_pending={} portal_cooldown={}", fields.item_portal.pending, fields.item_portal.cooldown);
    if (fields.animal) {
        const auto& t = fields.animal->timers;
        result += std::format(" animal_age={} in_love={} egg_lay_time={} no_ai={} no_gravity={}", t.age, t.in_love,
                              t.egg_lay_time ? std::to_string(*t.egg_lay_time) : "none", t.no_ai, fields.animal->no_gravity);
        if (const auto& a = fields.animal->activity; a != animal::BreedActivity{})
            result += std::format(" origin={} decision={} target={}.{} elapsed={}", static_cast<unsigned>(a.origin),
                                  static_cast<unsigned>(a.next), a.target.high, a.target.low, a.elapsed);
        if (const auto& a = fields.animal->activity; a.walking())
            result += std::format(" yaw_bits={} waypoint_code={}", a.yaw_bits(), a.waypoint_code);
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
    return std::format("presence {:016x}{:016x} at ({},{},{}) spectator={}", p.player.hi, p.player.lo, p.position.x, p.position.y,
                       p.position.z, p.spectator);
}
std::string text(const PlayerInventory& p) {
    std::string slots;
    if (p.avatar) {
        const auto& a = *p.avatar;
        slots = std::format("avatar ({},{},{}) mode={} health={} food={} ticks={} ",
                            a.position.x, a.position.y, a.position.z, a.game_mode, a.living.health, a.food, a.living.ticks_alive);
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

bool WorldDump::has_entity_identity() const {
    if (entity_namespace) return true;
    for (const auto& level : levels)
        for (const auto& e : level.entities)
            if (e.uuid != entity::Uuid{}) return true;
    return false;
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
    if (a.game_rules != b.game_rules) {
        for (const auto& [name, value] : a.game_rules)
            if (!b.game_rules.contains(name) || b.game_rules.at(name) != value)
                return std::format("game rule {}: {} != {}", name, value, b.game_rules.contains(name) ? std::to_string(b.game_rules.at(name)) : "unset");
        return "game rules: set only in the second";
    }
    if (a.day_time != b.day_time) return std::format("day time {} != {}", a.day_time, b.day_time);
    if (a.difficulty != b.difficulty) return std::format("difficulty {} != {}", a.difficulty, b.difficulty);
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
} // namespace

std::uint64_t digest(const WorldDump& d) {
    Hasher h;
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
        }
        h.add(l.presences.size());
        for (const auto& p : l.presences) { h.add(p.player.hi); h.add(p.player.lo); h.add(p.position); h.add(p.spectator); h.add(p.held); }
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
            for (const auto& s : be.slots) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
        }
        h.add(l.entities.size());
        for (const auto& e : l.entities) {
            const auto fields = e.fields();
            h.add(e.id.value);
            if (d.entity_namespace) { h.add(e.uuid.high); h.add(e.uuid.low); }
            h.add(static_cast<std::uint64_t>(e.kind)); h.add(e.position); h.add(e.velocity); h.add(contracts::pack_stack(fields.stack));
            h.add(fields.stack.components.hash());
            h.add(e.tick_count); h.add(static_cast<std::uint32_t>(fields.age)); h.add(e.last_tick); h.add(e.on_ground); h.add(fields.pickup_delay);
            h.add(e.returns); h.add(fields.carried.raw()); h.add(fields.fall_time); h.add(static_cast<std::uint32_t>(fields.fuse)); h.add(static_cast<std::uint32_t>(fields.health));
            h.add(fields.in_ground); h.add(static_cast<std::uint32_t>(fields.life)); h.add(static_cast<std::uint32_t>(fields.fire));
            h.add(fields.variant); h.add(fields.status); h.add(contracts::double_bits(fields.last_dy)); h.add(fields.in_water);
            h.add(e.piston_tick); h.add(e.piston_push);
            h.add(std::bit_cast<std::uint32_t>(fields.yaw)); h.add(fields.flipped); h.add(contracts::double_bits(e.fall_distance));
            h.add(static_cast<std::uint32_t>(fields.experience)); h.add(static_cast<std::uint32_t>(fields.orbs));
            h.add(e.seeded); h.add(e.own_random);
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
                    if (brain.walking()) {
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
                    h.add(injury.death_time);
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
        if (p.avatar) {
            const auto& a = *p.avatar;
            const auto& life = a.living;
            const auto real = [&](float value) { h.add(std::bit_cast<std::uint32_t>(value)); };
            h.add(0x6176617461720001ULL);
            h.add(static_cast<std::uint8_t>(a.dimension)); h.add(a.position);
            real(a.yaw); real(a.pitch); h.add(a.game_mode); h.add(a.held);
            h.add(a.on_ground); h.add(a.sprinting); h.add(contracts::double_bits(a.fall_distance));
            h.add(a.food); real(a.saturation); real(a.exhaustion); h.add(a.food_timer);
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
            }
            real(life.health); real(life.absorption); h.add(life.fire_ticks); h.add(life.air); h.add(life.frozen_ticks);
            h.add(life.hurt_cooldown); real(life.last_hurt); h.add(life.ticks_alive); h.add(life.dead);
            h.add(life.effects.size());
            for (const auto& effect : life.effects) {
                h.add(effect.id); h.add(effect.levels.size());
                for (const auto& level : effect.levels) {
                    h.add(level.amplifier); h.add(level.duration);
                    h.add(level.ambient); h.add(level.particles); h.add(level.icon);
                }
            }
        }
        h.add(p.player.hi); h.add(p.player.lo); h.add(contracts::pack_stack(p.cursor)); h.add(p.cursor.components.hash());
        for (const auto& s : p.slots) { h.add(contracts::pack_stack(s)); h.add(s.components.hash()); }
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
    }
    if (!d.scores.empty()) {
        const auto& scores = d.scores.image();
        const auto text = [&](std::string_view s) {
            h.add(s.size());
            for (unsigned char c : s) h.add(c);
        };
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

struct Entity::Legacy {
    // Older readers accepted an "empty" stack (zero id or zero count)
    // with other fields still populated, and compared signed zeros by value.
    ItemStack stack;
    double last_dy;
    float yaw;
};

namespace {
constexpr std::size_t slot(EntityKind kind) { return static_cast<std::size_t>(kind) - 1; }

auto& animal_payload(EntityKind kind, auto& payload) {
    switch (kind) {
    case EntityKind::chicken: return std::get<slot(EntityKind::chicken)>(payload);
    case EntityKind::cow: return std::get<slot(EntityKind::cow)>(payload);
    case EntityKind::sheep: return std::get<slot(EntityKind::sheep)>(payload);
    default: throw std::bad_variant_access{};
    }
}

bool valid_animal_record(EntityHeader e, EntityKind kind, const AnimalPayload& payload) {
    if (payload.injury.active() && payload.activity.origin != animal::BreedOrigin::born && !payload.activity.walking()) return false;
    if (payload.activity != animal::BreedActivity{}) {
        e.kind = kind; // During decode the header still has the old variant.
        return animal::valid_breeding_activity(e, payload);
    }
    const auto species = *animal_species(kind);
    return payload.no_gravity && e.seeded && e.velocity == Vec3{} && !e.piston_tick && e.piston_push == Vec3{} &&
           e.fall_distance == 0 && animal::valid({species, payload.timers, e.own_random});
}
} // namespace

AnimalPayload& Entity::animal() { return animal_payload(kind, payload_); }
const AnimalPayload& Entity::animal() const { return animal_payload(kind, payload_); }

void Entity::set_kind(EntityKind k) {
    switch (k) {
    case EntityKind::item: payload_.emplace<ItemPayload>(); break;
    case EntityKind::falling_block: payload_.emplace<FallingPayload>(); break;
    case EntityKind::primed_tnt: payload_.emplace<TntPayload>(); break;
    case EntityKind::arrow: payload_.emplace<ArrowPayload>(); break;
    case EntityKind::snowball: payload_.emplace<SnowballPayload>(); break;
    case EntityKind::minecart: payload_.emplace<MinecartPayload>(); break;
    case EntityKind::boat: payload_.emplace<BoatPayload>(); break;
    case EntityKind::experience_orb: payload_.emplace<OrbPayload>(); break;
    case EntityKind::chicken: payload_.emplace<slot(EntityKind::chicken)>(); break;
    case EntityKind::cow: payload_.emplace<slot(EntityKind::cow)>(); break;
    case EntityKind::sheep: payload_.emplace<slot(EntityKind::sheep)>(); break;
    default: throw std::invalid_argument("entity kind");
    }
    kind = k;
    legacy_.reset();
}

const ItemStack& Entity::saved_stack() const {
    static const ItemStack empty;
    if (kind == EntityKind::item) return item().stack;
    return legacy_ ? legacy_->stack : empty;
}

double Entity::saved_last_dy() const {
    if (kind == EntityKind::boat) return boat().last_dy;
    return legacy_ ? legacy_->last_dy : 0.0;
}

float Entity::saved_yaw() const {
    if (kind == EntityKind::minecart) return minecart().yaw;
    return legacy_ ? legacy_->yaw : 0.0f;
}

bool Entity::operator==(const Entity& b) const {
    if (static_cast<const EntityHeader&>(*this) != static_cast<const EntityHeader&>(b)) return false;
    if (!matches_kind() || !b.matches_kind()) return payload_ == b.payload_;
    return entity_descriptor(kind)->equal_payload(*this, b)
        && ((!legacy_ && !b.legacy_) || saved_stack() == b.saved_stack());
}

EntityFields Entity::fields() const {
    if (!matches_kind()) throw std::invalid_argument("entity payload kind");
    EntityFields f;
    f.stack = saved_stack();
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
        break;
    case EntityKind::primed_tnt: f.fuse = tnt().fuse; break;
    case EntityKind::arrow:
        f.in_ground = arrow().in_ground;
        f.life = arrow().life;
        f.fire = arrow().fire;
        break;
    case EntityKind::snowball: break;
    case EntityKind::minecart:
        f.in_water = minecart().in_water;
        f.flipped = minecart().flipped;
        break;
    case EntityKind::boat:
        f.variant = boat().variant;
        f.status = boat().status;
        break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep:
        f.animal = animal();
        break;
    }
    return f;
}

bool Entity::restore_fields(EntityKind k, const EntityFields& f) {
    if (!entity_descriptor(k) || !f.item_rotation.finite() || (k != EntityKind::item && f.item_rotation.bits())) return false;
    Entity next(k);
    switch (k) {
    case EntityKind::item:
        if (!f.item_portal.valid()) return false;
        next.item() = {f.stack, f.age, f.health, f.fire, f.pickup_delay, f.item_rotation, f.command_summon};
        next.item().portal = f.item_portal;
        next.item().no_gravity = f.item_no_gravity;
        break;
    case EntityKind::experience_orb: next.orb() = {f.experience, f.orbs, f.age, f.health}; break;
    case EntityKind::falling_block: next.falling() = {f.carried, f.fall_time}; break;
    case EntityKind::primed_tnt: next.tnt() = {f.fuse}; break;
    case EntityKind::arrow: next.arrow() = {f.in_ground, f.life, f.fire}; break;
    case EntityKind::snowball: break;
    case EntityKind::minecart: next.minecart() = {f.in_water, f.yaw, f.flipped}; break;
    case EntityKind::boat: next.boat() = {f.variant, f.status, f.last_dy}; break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep:
        if (!f.animal || !valid_animal_record(*this, k, *f.animal)) return false;
        // These records have no legacy encodings with inactive metadata.
        if (f.stack != ItemStack{} || std::signbit(f.last_dy) || std::signbit(f.yaw)) return false;
        next.animal() = *f.animal;
        break;
    }
    // An inactive stack with actual contents or a nonzero foreign field
    // cannot be represented by this kind. Reject it before discarding data.
    auto projected = next.fields();
    if (f.stack.empty()) projected.stack = f.stack;
    if (projected != f) return false;
    if ((k != EntityKind::item && f.stack != ItemStack{}) ||
        (k != EntityKind::boat && std::signbit(f.last_dy)) ||
        (k != EntityKind::minecart && std::signbit(f.yaw))) {
        next.legacy_ = std::make_shared<Legacy>(k == EntityKind::item ? ItemStack{} : f.stack,
                                               k == EntityKind::boat ? 0.0 : f.last_dy,
                                               k == EntityKind::minecart ? 0.0f : f.yaw);
    }
    kind = k;
    payload_ = std::move(next.payload_);
    legacy_ = std::move(next.legacy_);
    return true;
}

std::optional<std::string_view> entity_payload_fault(const Entity& e) {
    if (!e.matches_kind()) return "entity state of another kind";
    switch (e.kind) {
    case EntityKind::item: {
        const auto& it = e.item();
        if (!items::valid(it.stack.item) || it.stack.count < 1 || it.stack.count > items::max_stack(it.stack)
            || it.stack.damage > items::max_damage(it.stack) || it.pickup_delay > item_pickup_never)
            return "entity stack";
        if (!it.rotation.finite()) return "item rotation";
        if (!it.portal.valid() || (it.portal.active() && !valid_velocity(e.velocity))) return "item portal state";
        if (const auto source = it.portal.nether_entry) {
            constexpr double reach = max_entity_speed + 2.;
            if (!contracts::finite(e.position) || std::abs(e.position.x - source->x) > reach ||
                std::abs(e.position.y - source->y) > reach || std::abs(e.position.z - source->z) > reach)
                return "distant item portal contact";
        }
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
        if (a.life < 0 || a.life > 32767 || a.fire < -32768 || a.fire > 32767) return "arrow state";
        break;
    }
    case EntityKind::boat: {
        const auto& b = e.boat();
        if (b.variant >= boat_types.size() || b.status > 5 || !std::isfinite(b.last_dy) || std::abs(b.last_dy) > 64.0) return "boat state";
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
        if (!std::isfinite(e.minecart().yaw) || std::abs(e.minecart().yaw) >= 360.0f) return "minecart yaw";
        break;
    case EntityKind::snowball: break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep:
        if (!valid_animal_record(e, e.kind, e.animal())) return "stationary animal state";
        break;
    }
    return std::nullopt;
}

} // namespace circuit::gameplay
