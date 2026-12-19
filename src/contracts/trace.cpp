// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/trace.hpp>
#include <format>

namespace circuit::contracts {
namespace {
std::string_view kind_name(TraceKind kind) {
    switch (kind) {
    case TraceKind::command_applied: return "command_applied";
    case TraceKind::command_rejected: return "command_rejected";
    case TraceKind::block_changed: return "block_changed";
    case TraceKind::tick_scheduled: return "tick_scheduled";
    case TraceKind::tick_executed: return "tick_executed";
    case TraceKind::block_event_queued: return "block_event_queued";
    case TraceKind::block_event_executed: return "block_event_executed";
    case TraceKind::chain_truncated: return "chain_truncated";
    case TraceKind::inventory_changed: return "inventory_changed";
    case TraceKind::entity_spawned: return "entity_spawned";
    case TraceKind::entity_changed_chunk: return "entity_changed_chunk";
    case TraceKind::entity_removed: return "entity_removed";
    case TraceKind::chunk_loaded: return "chunk_loaded";
    case TraceKind::chunk_unloaded: return "chunk_unloaded";
    case TraceKind::chunk_level_changed: return "chunk_level_changed";
    case TraceKind::piston_blocked: return "piston_blocked";
    case TraceKind::entity_stack_changed: return "entity_stack_changed";
    case TraceKind::signal_changed: return "signal_changed";
    case TraceKind::player_slot_changed: return "player_slot_changed";
    case TraceKind::container_opened: return "container_opened";
    case TraceKind::entity_spawn_position: return "entity_spawn_position";
    case TraceKind::entity_spawn_velocity: return "entity_spawn_velocity";
    case TraceKind::level_random_draw: return "level_random_draw";
    case TraceKind::entity_loaded: return "entity_loaded";
    case TraceKind::explosion: return "explosion";
    case TraceKind::player_experience_changed: return "player_experience_changed";
    case TraceKind::player_level_reached: return "player_level_reached";
    case TraceKind::arrow_shot_sound: return "arrow_shot_sound";
    case TraceKind::pearl_hit: return "pearl_hit";
    case TraceKind::animal_splash_hurt: return "animal_splash_hurt";
    case TraceKind::splash_extinguished: return "splash_extinguished";
    case TraceKind::spawn_egg_sound: return "spawn_egg_sound";
    case TraceKind::spawn_egg_child: return "spawn_egg_child";
    case TraceKind::splash_hit: return "splash_hit";
    case TraceKind::bottle_hit: return "bottle_hit";
    case TraceKind::egg_hit: return "egg_hit";
    case TraceKind::egg_hatched: return "egg_hatched";
    case TraceKind::pearl_throw_sound: return "pearl_throw_sound";
    case TraceKind::pearl_arrival: return "pearl_arrival";
    case TraceKind::endermite_hurt: return "endermite_hurt";
    case TraceKind::endermite_attack: return "endermite_attack";
    case TraceKind::endermite_projectile_hurt: return "endermite_projectile_hurt";
    case TraceKind::tool_use: return "tool_use";
    case TraceKind::cake_use: return "cake_use";
    case TraceKind::vessel_use: return "vessel_use";
    case TraceKind::container_use: return "container_use";
    case TraceKind::cauldron_contact: return "cauldron_contact";
    case TraceKind::splash_throw_sound: return "splash_throw_sound";
    case TraceKind::bottle_throw_sound: return "bottle_throw_sound";
    case TraceKind::egg_throw_sound: return "egg_throw_sound";
    case TraceKind::snowball_throw_sound: return "snowball_throw_sound";
    case TraceKind::animal_snowball_hit: return "animal_snowball_hit";
    case TraceKind::snowball_hit: return "snowball_hit";
    case TraceKind::arrow_hit_sound: return "arrow_hit_sound";
    case TraceKind::arrow_faded: return "arrow_faded";
    case TraceKind::player_bow_broken: return "player_bow_broken";
    case TraceKind::player_arrow_source: return "player_arrow_source";
    case TraceKind::player_splash_source: return "player_splash_source";
    case TraceKind::animal_splash_effect: return "animal_splash_effect";
    case TraceKind::player_splash_effect: return "player_splash_effect";
    case TraceKind::player_attack: return "player_attack";
    case TraceKind::player_strike: return "player_strike";
    case TraceKind::player_impulse: return "player_impulse";
    case TraceKind::player_hurt: return "player_hurt";
    case TraceKind::animal_love_started: return "animal_love_started";
    case TraceKind::animal_bred: return "animal_bred";
    case TraceKind::animal_void_hurt: return "animal_void_hurt";
    case TraceKind::player_spawn_block: return "player_spawn_block";
    case TraceKind::sheep_sheared: return "sheep_sheared";
    case TraceKind::sheep_grazing: return "sheep_grazing";
    case TraceKind::player_sleep: return "player_sleep";
    case TraceKind::animal_fall_hurt: return "animal_fall_hurt";
    case TraceKind::animal_landing_particles: return "animal_landing_particles";
    case TraceKind::animal_arrow_hurt: return "animal_arrow_hurt";
    case TraceKind::animal_arrow_burn: return "animal_arrow_burn";
    case TraceKind::animal_lava_hurt: return "animal_lava_hurt";
    case TraceKind::animal_environment_hurt: return "animal_environment_hurt";
    case TraceKind::creature_drown: return "creature_drown";
    case TraceKind::animal_magic_hurt: return "animal_magic_hurt";
    case TraceKind::animal_arrow_sound: return "animal_arrow_sound";
    case TraceKind::player_give: return "player_give";
    case TraceKind::give_feedback: return "give_feedback";
    case TraceKind::animal_strike: return "animal_strike";
    case TraceKind::animal_strike_sound: return "animal_strike_sound";
    case TraceKind::animal_strike_motion: return "animal_strike_motion";
    case TraceKind::sheep_dyed: return "sheep_dyed";
    case TraceKind::sheep_wool_changed: return "sheep_wool_changed";
    case TraceKind::player_blast: return "player_blast";
    case TraceKind::spawner_reset: return "spawner_reset";
    case TraceKind::level_event: return "level_event";
    case TraceKind::recipe_used: return "recipe_used";
    case TraceKind::recipe_ghost: return "recipe_ghost";
    case TraceKind::sound_played: return "sound_played";
    case TraceKind::beacon_effects: return "beacon_effects";
    }
    return "unknown";
}
} // namespace

std::string describe(const TraceRecord& r) {
    // Overworld records keep their short form; other levels are named.
    const auto level = r.key.level == 0 ? std::string{} : std::format(" level={}", dimension_name(static_cast<DimensionId>(r.key.level)));
    const auto in = r.dimension == DimensionId::overworld ? std::string{} : std::format(" in {}", dimension_name(r.dimension));
    return std::format("t={}{} {} root={} seq={} {} pos=({},{},{}){} a={} b={} c={}", r.key.tick, level,
        phase_name(r.key.phase), r.key.root, r.key.seq, kind_name(r.kind), r.pos.x, r.pos.y, r.pos.z, in,
        r.a, r.b, r.c);
}

std::optional<std::size_t> first_divergence(std::span<const TraceRecord> a, std::span<const TraceRecord> b) {
    const auto n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i)
        if (!(a[i] == b[i])) return i;
    if (a.size() != b.size()) return n;
    return std::nullopt;
}

} // namespace circuit::contracts
