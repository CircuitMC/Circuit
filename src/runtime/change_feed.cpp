// SPDX-License-Identifier: AGPL-3.0-only
#include "projection.hpp"
#include <algorithm>
#include <bit>
#include <set>
#include <stdexcept>
#include <tuple>

namespace circuit::runtime {
namespace {
using contracts::BlockPos;
using contracts::ChunkPos;
using contracts::DimensionId;
using gameplay::LevelDump;

// Visit each difference in canonical key order. Either endpoint may
// be absent. Keep both when an entity moves from one column to another.
template <class T, class Key, class Out, class Equal = std::equal_to<>>
void diff_sorted(const std::vector<T>& a, const std::vector<T>& b, Key key, Out out, Equal equal = {}) {
    std::size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        if (j == b.size() || (i < a.size() && key(a[i]) < key(b[j]))) out(&a[i++], nullptr);
        else if (i == a.size() || key(b[j]) < key(a[i])) out(nullptr, &b[j++]);
        else {
            if (!equal(a[i], b[j])) out(&a[i], &b[j]);
            ++i;
            ++j;
        }
    }
}

bool world_changed(const gameplay::WorldDump& before, const gameplay::WorldDump& after) {
    return before.day_time != after.day_time || before.weather != after.weather || before.difficulty != after.difficulty
        || before.default_game_mode != after.default_game_mode
        || before.game_rules != after.game_rules || before.tickets != after.tickets || before.players != after.players
        || before.scores != after.scores || before.bossbars != after.bossbars
        || before.command_storage != after.command_storage
        || before.maps != after.maps || before.last_map_id != after.last_map_id;
}

// Checkpoints preserve floating-point bits, including the sign of zero.
// Keep the ordinary numeric equality of the final-state change feed.
auto float_bits(float value) { return std::bit_cast<std::uint32_t>(value); }

auto vector_bits(contracts::Vec3 v) {
    return std::tuple{contracts::double_bits(v.x), contracts::double_bits(v.y), contracts::double_bits(v.z)};
}

bool same_entity(const gameplay::Entity& a, const gameplay::Entity& b) {
    const auto bits = [](const gameplay::Entity& e) {
        return std::tuple{vector_bits(e.position), vector_bits(e.velocity), vector_bits(e.piston_push),
                          contracts::double_bits(e.fall_distance), contracts::double_bits(e.saved_last_dy()), float_bits(e.saved_yaw()),
                          e.kind == gameplay::EntityKind::item ? e.item().rotation.bits() : 0};
    };
    return a == b && bits(a) == bits(b);
}

bool world_header_changed(const gameplay::WorldDump& a, const gameplay::WorldDump& b) {
    const auto progress = [](const gameplay::PlayerInventory& p) {
        static const gameplay::PlayerAvatar empty{};
        const auto& a = p.avatar ? *p.avatar : empty;
        return std::tuple{float_bits(p.xp_progress), vector_bits(a.position), float_bits(a.yaw), float_bits(a.pitch),
                          contracts::double_bits(a.fall_distance), float_bits(a.saturation), float_bits(a.exhaustion),
                          float_bits(a.living.health), float_bits(a.living.absorption), float_bits(a.living.last_hurt)};
    };
    return a.time != b.time || a.next_entity_id != b.next_entity_id || a.started != b.started
        || a.entity_namespace != b.entity_namespace || a.sequence_settings != b.sequence_settings || world_changed(a, b)
        || float_bits(a.weather.rain_level) != float_bits(b.weather.rain_level)
        || float_bits(a.weather.thunder_level) != float_bits(b.weather.thunder_level)
        || !std::ranges::equal(a.players, b.players, {}, progress, progress);
}

bool level_changed(const LevelDump& a, const LevelDump& b) {
    const auto position = [](const gameplay::Presence& p) { return vector_bits(p.position); };
    return a.next_suborder != b.next_suborder || a.next_block_entity_order != b.next_block_entity_order
        || a.block_events != b.block_events || a.presences != b.presences || a.last_active != b.last_active
        || !std::ranges::equal(a.presences, b.presences, {}, position, position)
        || a.random != b.random || a.random_tick != b.random_tick || a.sequences != b.sequences;
}

constexpr auto by_pos = [](const auto& entry) { return entry.first; };
constexpr auto by_id = [](const gameplay::Entity& e) { return e.id; };
constexpr auto by_chunk = [](const LevelDump::Chunk& c) { return c.pos; };

} // namespace

bool detail::visible(contracts::TraceKind kind) {
    using enum contracts::TraceKind;
    switch (kind) {
    case command_applied: case command_rejected:
    case pearl_hit:
    case endermite_hurt: case endermite_attack: case endermite_projectile_hurt:
    case tool_use: case cake_use: case vessel_use: case container_use: case cauldron_contact:
    case splash_hit: case splash_extinguished: case animal_splash_hurt:
    case bottle_hit:
    case pearl_throw_sound: case pearl_arrival:
    case splash_throw_sound: case bottle_throw_sound:
    case egg_throw_sound: case egg_hit: case egg_hatched:
    case spawn_egg_sound: case spawn_egg_child:
    case snowball_throw_sound: case snowball_hit: case animal_snowball_hit:
    case arrow_shot_sound: case arrow_hit_sound: case arrow_faded: case player_bow_broken:
    case player_splash_source: case player_splash_effect: case animal_splash_effect:
    case player_arrow_source: case player_attack: case player_strike: case player_impulse: case player_hurt: case player_blast:
    case block_changed: case block_event_queued: case block_event_executed:
    case inventory_changed: case player_slot_changed: case container_opened:
    case entity_spawned: case entity_loaded: case entity_spawn_position: case entity_spawn_velocity:
    case entity_changed_chunk: case entity_removed: case entity_stack_changed:
    case player_spawn_block: case player_sleep:
    case animal_love_started: case animal_bred: case animal_void_hurt: case sheep_sheared: case sheep_grazing:
    case sheep_dyed: case sheep_wool_changed:
    case animal_magic_hurt: case animal_arrow_sound: case animal_lava_hurt:
    case animal_environment_hurt:
    case creature_drown:
    case player_give: case give_feedback: case animal_strike: case animal_strike_sound: case animal_strike_motion:
    case animal_fall_hurt: case animal_arrow_hurt: case animal_arrow_burn: case animal_landing_particles: case spawner_reset:
    case chunk_loaded: case chunk_unloaded: case chunk_level_changed:
    case explosion: case player_experience_changed: case level_event:
    case recipe_used: case recipe_ghost: case sound_played: case beacon_effects: case player_level_reached:
        return true;
    case tick_scheduled: case tick_executed: case chain_truncated:
    case piston_blocked: case signal_changed: case level_random_draw:
        return false;
    }
    return false;
}

std::optional<gameplay::PlayerInventory> detail::inventory(const gameplay::WorldDump& state, contracts::PlayerKey key) {
    const auto it = std::ranges::lower_bound(state.players, key, {}, &gameplay::PlayerInventory::player);
    if (it == state.players.end() || it->player != key) return std::nullopt;
    return *it;
}

std::optional<gameplay::PlayerInventory> Engine::player(contracts::PlayerKey key) const {
    return detail::inventory(dump(), key);
}

ChangeFeed changes_between(const gameplay::WorldDump& before, const gameplay::WorldDump& after) {
    return detail::project_changes(before, after, {});
}

ChangeFeed detail::project_changes(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                                   const ColumnReuseByLevel& reuse) {
    ChangeFeed feed;
    for (const auto level : contracts::level_order) {
        const auto& a = before.level(level);
        const auto& b = after.level(level);
        const auto& same = reuse[static_cast<std::size_t>(level)];
        if (same.same_payload) {
            for (const auto pos : same.inhabited) feed.chunks.push_back({level, pos});
            continue;
        }
        using Block = decltype(a.blocks)::value_type;
        diff_sorted(a.blocks, b.blocks, by_pos, [&](const Block* old, const Block* now) {
            if (now) feed.blocks.push_back({level, now->first, *gameplay::BlockState::decode(now->second)});
            else feed.blocks.push_back({level, old->first, gameplay::blocks::air()});
        });
        const auto collect = [level]<class T>(const std::vector<T>& left, const std::vector<T>& right, auto key, auto& output) {
            diff_sorted(left, right, key, [&](const T* old, const T* now) {
                output.emplace_back(level, key(now ? *now : *old));
            });
        };
        collect(a.block_entities, b.block_entities, by_pos, feed.block_entities);
        collect(a.entities, b.entities, by_id, feed.entities);
        collect(a.chunks, b.chunks, by_chunk, feed.chunks);
    }
    feed.world = world_changed(before, after);
    return feed;
}

PersistenceChanges persistence_between(const gameplay::WorldDump& before, const gameplay::WorldDump& after) {
    return detail::project_persistence(before, after, {});
}

PersistenceChanges detail::project_persistence(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                                               const ColumnReuseByLevel& reuse) {
    PersistenceChanges dirty;
    dirty.world = world_header_changed(before, after);
    for (const auto level : contracts::level_order) {
        const auto& a = before.level(level);
        const auto& b = after.level(level);
        const auto present = [level](const gameplay::WorldDump& state) {
            return std::ranges::find(state.levels, level, &LevelDump::dimension) != state.levels.end();
        };
        if (present(before) != present(after) || level_changed(a, b)) dirty.levels.push_back(level);

        const auto& same = reuse[static_cast<std::size_t>(level)];
        if (same.same_payload) {
            for (const auto pos : same.inhabited) dirty.columns.push_back({level, pos});
            continue;
        }
        std::set<ChunkPos> changed;
        const auto mark = [&]<class T, class Equal = std::equal_to<>>(const std::vector<T>& left, const std::vector<T>& right,
                                                                     auto key, auto owner, Equal equal = {}) {
            diff_sorted(left, right, key, [&](const T* old, const T* now) {
                if (old) changed.insert(owner(*old));
                if (now) changed.insert(owner(*now));
            }, equal);
        };
        const auto column = [](const auto& entry) { return chunk_of(entry.first); };
        mark(a.chunks, b.chunks, by_chunk, by_chunk);
        mark(a.blocks, b.blocks, by_pos, column);
        mark(a.block_entities, b.block_entities, by_pos, column);
        mark(a.entities, b.entities, by_id, [](const gameplay::Entity& e) {
            return chunk_of(contracts::block_of({e.position.x, 0, e.position.z}));
        }, same_entity);
        mark(a.ticks, b.ticks, [](const LevelDump::PendingTick& p) {
            return std::tuple{p.list, p.tick.due, p.tick.priority, p.tick.suborder};
        }, [](const LevelDump::PendingTick& p) { return chunk_of(p.tick.pos); });
        mark(a.turn_offs, b.turn_offs, std::identity{}, column);
        for (const auto pos : changed) dirty.columns.push_back({level, pos});
    }
    return dirty;
}

std::vector<contracts::TraceRecord> visible_events(std::span<const contracts::TraceRecord> trace) {
    std::vector<contracts::TraceRecord> events;
    for (const auto& record : trace)
        if (detail::visible(record.kind)) events.push_back(record);
    return events;
}


bool Engine::entity_occupied(entity::Uuid) const {
    throw std::logic_error("engine has no entity reservation index");
}

CommandPrefix Engine::apply_command_prefix(const std::vector<contracts::Command>&) {
    throw std::logic_error("engine has no command phase");
}

CommandPrefix capture_command_prefix(contracts::Tick target, std::uint64_t first_root,
                                     std::span<const contracts::TraceRecord> records,
                                     const std::map<contracts::PlayerKey, gameplay::PlayerInventory>& inventories) {
    CommandPrefix result{target, first_root, visible_events(records), {}};
    std::set<std::pair<contracts::PlayerKey, std::uint8_t>> touched;
    for (const auto& event : result.events) {
        if (event.kind != contracts::TraceKind::player_slot_changed) continue;
        const auto slot = event.c >> 48;
        if (slot <= contracts::player_slots)
            touched.emplace(contracts::PlayerKey{event.a, event.b}, static_cast<std::uint8_t>(slot));
    }
    result.slots.reserve(touched.size());
    for (const auto& [key, slot] : touched) {
        const auto it = inventories.find(key);
        if (it == inventories.end()) {
            result.slots.push_back({key, slot, {}});
        } else {
            const auto& inventory = it->second;
            const auto& stack = slot == contracts::player_slots ? inventory.cursor : inventory.slots[slot];
            result.slots.push_back({key, slot, stack});
        }
    }
    return result;
}

} // namespace circuit::runtime
