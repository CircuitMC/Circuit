// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/items.hpp>
#include "projection.hpp"
#include "../gameplay/mount.hpp"
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/contracts/bundle_use.hpp>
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
        || before.spawn_monsters != after.spawn_monsters
        || before.traders != after.traders
        || before.insomnia_delay != after.insomnia_delay
        || before.patrol_delay != after.patrol_delay
        || before.raids != after.raids
        || before.spawn_water_ambient != after.spawn_water_ambient
        || before.end_fight != after.end_fight
        || before.default_game_mode != after.default_game_mode
        || before.world_spawn != after.world_spawn || before.command_blocks != after.command_blocks
        || before.forced_modes != after.forced_modes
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
        || a.random != b.random || a.random_tick != b.random_tick || a.sequences != b.sequences
        || a.pending_structures != b.pending_structures;
}

constexpr auto by_pos = [](const auto& entry) { return entry.first; };
constexpr auto by_id = [](const gameplay::Entity& e) { return e.id; };
constexpr auto by_chunk = [](const LevelDump::Chunk& c) { return c.pos; };

} // namespace

bool detail::visible(contracts::TraceKind kind) {
    using enum contracts::TraceKind;
    switch (kind) {
    case command_applied: case command_rejected: case placement_result:
    case pearl_hit:
    case endermite_hurt: case endermite_attack: case endermite_projectile_hurt:
    case spider_hurt: case spider_attack: case spider_projectile_hurt: case spider_poison:
    case horse_hurt: case armor_stand_hurt: case camel_hurt: case allay_hurt:
    case hoglin_hurt: case piglin_hurt: case piglin_brute_hurt: case zoglin_hurt:
    case villager_hurt: case zombie_villager_hurt: case resident_status: case resident_conversion:
    case merchant_open: case merchant_closed: case merchant_trade: case merchant_slots: case villager_talk:
    case resident_collect: case resident_work:
    case stand_struck: case stand_position: case nether_conversion:
    case mount_board: case mount_leave: case mount_open: case mount_equipment: case mount_status:
    case horse_eat: case horse_angry: case camel_eat: case horse_saddle: case horse_dress:
    case camel_saddle: case horse_jump: case camel_dash:
    case camel_dash_ready: case camel_sit: case camel_stand: case saddle_shear:
    case pig_saddle: case pig_boost: case camel_pose:
    case strider_hurt: case strider_saddle: case strider_boost:
    case strider_eat: case strider_retreat: case strider_happy:
    case donkey_hurt: case mule_hurt: case skeleton_horse_hurt:
    case zombie_horse_hurt: case llama_hurt: case trader_llama_hurt:
    case donkey_chest: case mule_chest: case llama_chest:
    case llama_dress: case donkey_eat: case mule_eat:
    case llama_eat: case donkey_angry: case mule_angry:
    case llama_angry: case pack_chest: case pack_slot:
    case llama_spit: case llama_spit_hit: case player_spit_hit: case horse_trap:
    case happy_ghast_hurt: case ghast_harness: case ghast_shear:
    case pillager_hurt: case vindicator_hurt: case evoker_hurt:
    case ravager_hurt: case vex_hurt: case illusioner_hurt:
    case vindicator_attack: case ravager_attack: case vex_attack:
    case pillager_shot: case pillager_draw: case pillager_draw_middle:
    case pillager_loaded: case illusioner_shoot: case ravager_stunned:
    case ravager_roar: case vex_charge:
    case ravager_wave:
    case fang_open: case fang_strike: case fang_hurt:
    case spell_start: case spell_cast: case wololo:
    case spell_effect:
    case raid_conversion: case raid_open: case raid_horn:
    case raid_victory: case raid_loss: case raid_stop:
    case raid_hero:
    case bat_hurt: case parrot_hurt: case wolf_hurt:
    case ocelot_hurt: case turtle_hurt: case squid_hurt:
    case glow_squid_hurt: case dolphin_hurt: case axolotl_hurt:
    case frog_hurt: case tadpole_hurt: case bee_hurt:
    case armadillo_hurt: case goat_hurt: case panda_hurt:
    case fox_hurt: case rabbit_hurt: case polar_bear_hurt:
    case mooshroom_hurt: case sniffer_hurt: case wandering_trader_hurt:
    case wild_eat: case wild_milk: case wild_bowl:
    case armadillo_brush: case mooshroom_shear: case wolf_dress:
    case wolf_shear: case wolf_repair:
    case frog_lay: case frog_hatch: case turtle_lay:
    case turtle_crack: case turtle_hatch: case sniffer_lay:
    case sniffer_crack: case sniffer_hatch: case tadpole_grow:
    case armadillo_shed: case turtle_shed:
    case axolotl_captured: case tadpole_captured:
    case axolotl_attack: case frog_tongue: case frog_swallow:
    case tadpole_flop: case dolphin_jump: case squid_squirt:
    case glow_squid_squirt:
    case wolf_attack: case wolf_shake: case wolf_stop_shaking:
    case bat_takeoff: case parrot_imitate: case parrot_call:
    case bee_attack: case bee_sting: case bee_pollinate:
    case bee_grow:
    case hive_enter: case hive_exit: case hive_shear:
    case hive_bottle: case hive_edit:
    case armadillo_roll: case armadillo_land: case armadillo_peek:
    case armadillo_open: case armadillo_idle:
    case goat_lower: case goat_lift: case goat_prepare:
    case goat_impact: case goat_horn: case goat_jump:
    case goat_attack:
    case panda_attack: case panda_sneeze: case panda_prepare:
    case panda_chew: case panda_unhappy: case fox_attack:
    case fox_chew: case fox_spit: case fox_pick:
    case fox_dive: case rabbit_attack: case rabbit_hop:
    case rabbit_nibble: case bear_attack: case bear_warn:
    case sniffer_scent: case sniffer_sniff: case sniffer_search:
    case sniffer_dig: case sniffer_drop: case sniffer_rise:
    case sniffer_happy:
    case trader_drink: case trader_milk: case trader_hide:
    case trader_reveal:
    case frame_place: case frame_add: case frame_rotate:
    case frame_empty: case frame_break: case painting_place:
    case painting_break:
    case interact_use: case interact_hit:
    case giant_hurt: case creaking_hurt: case creaking_active:
    case creaking_rest: case creaking_watch: case creaking_release:
    case creaking_swing: case creaking_recoil: case creaking_crumble:
    case creaking_fell:
    case heart_call: case heart_hit: case heart_idle:
    case resin_grow:
    case eye_launch: case eye_burst: case eye_return:
    case soul_step:
    case mace_slam: case mace_bystander: case weapon_burst:
    case armor_thorns:
    case player_thorns:
    case weapon_wind_block:
    case wither_hurt: case snow_golem_hurt: case shulker_hurt:
    case guardian_hurt: case elder_guardian_hurt: case phantom_hurt:
    case snow_golem_built: case wither_built:
    case wither_blast_source: case wither_spawn:
    case skull_source: case player_skull_source: case bullet_source:
    case player_bullet_source: case skull_blast_source: case player_skull_blast_source:
    case shulker_open: case shulker_close: case shulker_shoot:
    case shulker_teleport: case bullet_broken: case bullet_impact:
    case snow_golem_shoot: case snow_golem_sheared:
    case snowball_mob_source:
    case guardian_charge: case guardian_ray: case guardian_attack:
    case guardian_thorns: case elder_curse: case guardian_flop:
    case phantom_swoop: case phantom_attack: case phantom_bite:
    case cat_hiss:
    case goggles_down: case goggles_up: case ghast_grow:
    case ghastling_feed: case ghastling_spawn: case ghast_hydration:
    case ghast_riding:
    case lead_tie: case lead_untie: case lead_snap: case lead_cut:
    case knot_place: case knot_break: case lead_change:
    case mob_collect: case allay_copy: case allay_throw:
    case piglin_jealous: case piglin_admire: case piglin_angry: case piglin_retreat:
    case hoglin_attack: case piglin_attack: case brute_attack: case zoglin_attack:
    case piglin_shot: case piglin_draw: case piglin_loaded: case piglin_idle: case piglin_draw_middle:
    case breeze_hurt: case breeze_inhale: case breeze_jump: case breeze_land:
    case breeze_slide: case breeze_charge: case breeze_shoot: case breeze_deflect:
    case wind_throw: case wind_source: case player_wind_source: case wind_burst:
    case wind_deflected:
    case wind_block:
    case witch_hurt: case witch_drink: case witch_throw: case witch_splash_source:
    case cat_hurt: case cat_status: case cat_attack: case cat_eat:
    case blaze_hurt: case ghast_hurt: case blaze_attack:
    case warden_hurt: case warden_projectile_hurt: case warden_attack: case warden_sonic:
    case warden_status: case warden_sound: case warden_beam:
    case dragon_phase: case dragon_struck: case dragon_hurt: case dragon_attack:
    case dragon_charge: case dragon_death: case dragon_heal: case dragon_sound:
    case dragon_shooter:
    case gateway_pulse: case gateway_arrival: case gateway_link:
    case fireball_source: case player_fireball_source:
    case fireball_blast_source: case player_fireball_blast_source:
    case dragon_cloud_source: case player_dragon_cloud_source:
    case fireball_detonation: case fireball_deflected:
    case enderman_hurt: case enderman_attack: case enderman_projectile_hurt:
    case enderman_teleport: case enderman_carry:
    case slime_hurt: case slime_attack: case slime_projectile_hurt: case slime_sound:
    case silverfish_hurt: case silverfish_attack: case silverfish_projectile_hurt:
    case iron_golem_hurt: case iron_golem_attack: case iron_golem_projectile_hurt:
    case mob_melee_source: case iron_golem_repair:
    case silverfish_smoke: case iron_golem_built:
    case undead_variant_hurt: case undead_variant_projectile_hurt: case husk_conversion: case undead_affliction:
    case hostile_hurt: case hostile_attack: case hostile_projectile_hurt:
    case drowned_conversion:
    case piglin_angry_sound:
    case fish_flop:
    case crystal_detonation: case crystal_blast_source: case crystal_struck:
    case creeper_igniter: case creeper_blast_source:
    case creeper_fuse:
    case player_glide:
    case fish_captured: case fish_released: case fish_hurt: case fish_projectile_hurt:
    case pufferfish_puff: case pufferfish_sting: case pufferfish_poison: case pufferfish_mob_source:
    case piglin_conversion:
    case skeleton_conversion: case skeleton_shoot: case skeleton_arrow_source: case bogged_sheared:
    case death_protection:
    case tool_use: case cake_use: case bundle_use: case vessel_use: case container_use: case cauldron_contact:
    case jukebox_playback: case jukebox_note: case tripwire_sound:
    case decorated_pot_use: case decorated_pot_wobble: case sponge_sound:
    case bell_sound: case bell_swing: case copper_bulb_sound:
    case campfire_sound: case campfire_slot: case scaffold_place: case loot_granted:
    case sign_open: case sign_action: case sign_text:
    case vibration_source: case vibration_travel: case sensor_click: case vibration_resonance:
    case shrieker_warning: case player_darkness:
    case conduit_sound: case conduit_power: case conduit_place: case conduit_target:
    case brush_stroke: case brush_complete: case brush_update: case brush_shatter:
    case trial_update: case trial_event: case trial_sound: case trial_omen:
    case ominous_item_ready: case ominous_item_appears: case ominous_item_launch:
    case boat_board: case boat_leave: case boat_pickup: case boat_release:
    case boat_paddles: case boat_paddle_land: case boat_paddle_water:
    case boat_struck: case boat_damaged: case boat_slot_changed:
    case command_kill: case command_kill_origin: case command_effect:
    case cart_slot_changed: case cart_struck: case cart_spawner_reset:
    case cart_primed: case cart_blast_source: case cart_damaged: case player_cart_blast_source:
    case catalyst_bloom: case sculk_spread: case sculk_charge:
    case dispenser_action: case dispensed_equipment: case workstation_use:
    case splash_hit: case splash_extinguished: case animal_splash_hurt:
    case bottle_hit:
    case pearl_throw_sound: case pearl_arrival:
    case lingering_throw_sound:
    case splash_throw_sound: case bottle_throw_sound:
    case egg_throw_sound: case egg_hit: case egg_hatched:
    case spawn_egg_sound: case spawn_egg_child:
    case snowball_throw_sound: case snowball_hit: case animal_snowball_hit:
    case crossbow_loaded: case crossbow_shot_sound: case crossbow_hit_sound: case piercing_arrow_source:
    case firework_launch: case firework_burst: case firework_damage_source:
    case trident_throw_sound: case trident_hit_sound: case trident_damage_source: case drowned_trident_source:
    case trident_return_sound: case trident_ground_sound: case trident_spin_sound:
    case lightning_sparks: case trident_thunder_sound:
    case arrow_shot_sound: case arrow_hit_sound: case arrow_faded: case player_bow_broken:
    case player_splash_source: case player_splash_effect: case animal_splash_effect:
    case player_cloud_effect: case animal_cloud_effect:
    case fishing_cast: case fishing_reel: case fishing_bite: case fishing_pull:
    case fishing_particles: case fishing_splash: case fishing_pull_entity: case fishing_impulse:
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
    // Keep command block diagnostics in the trace. The persistent
    // block entity image is collected independently of visibility.
    case block_executed: case command_edited: case cart_executed: case cart_edited:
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
                                     const std::map<contracts::PlayerKey, gameplay::PlayerInventory>& inventories,
                                     const std::map<std::pair<contracts::DimensionId, contracts::EntityId>,
                                                    gameplay::Entity>& appearances,
                                     std::span<const contracts::Command> admitted,
                                     const std::map<contracts::OrderKey, gameplay::food::Protection>& protections,
                                     const std::function<const gameplay::BlockEntity*(
                                         contracts::DimensionId, contracts::BlockPos)>& block_entity,
                                     const std::function<const gameplay::Entity*(
                                         contracts::DimensionId, contracts::EntityId)>& cart) {
    CommandPrefix result{target, first_root, visible_events(records), {}};
    std::set<std::pair<contracts::PlayerKey, std::uint8_t>> touched;
    std::set<std::uint64_t> closing, unfastened, leashing;
    for (const auto& e : result.events)
        if (e.kind == contracts::TraceKind::lead_change) leashing.insert(e.key.root);
    for (const auto& e : result.events)
        if (e.kind == contracts::TraceKind::merchant_closed) closing.insert(e.key.root);
    // An experience orb draws its first motion from the identity it gets at
    // birth, after the snapshot. The spawn records hold the final motion.
    const auto birth = [&](std::size_t i, gameplay::Entity image) {
        if (image.kind != gameplay::EntityKind::experience_orb) return image;
        if (i + 2 >= result.events.size() || result.events[i + 2].kind != contracts::TraceKind::entity_spawn_velocity)
            throw std::logic_error("missing frozen orb motion");
        const auto& motion = result.events[i + 2];
        image.velocity = {std::bit_cast<double>(motion.a), std::bit_cast<double>(motion.b),
                          std::bit_cast<double>(motion.c)};
        return image;
    };
    for (std::size_t i = 0; i < result.events.size(); ++i) {
        const auto& event = result.events[i];
        const auto* input = event.key.phase == contracts::Phase::commands && event.key.root >= first_root &&
            event.key.root - first_root < admitted.size() ? &admitted[event.key.root - first_root] : nullptr;
        if (input) {
            using namespace contracts;
            const auto* use = std::get_if<PlayerUse>(&input->body);
            const auto* visit = std::get_if<PlayerVisit>(&input->body);
            const auto* trade = std::get_if<PlayerMerchant>(&input->body);
            const bool released = closing.contains(event.key.root);
            if (event.kind == TraceKind::lead_change) {
                const EntityId id{event.a};
                const auto* image = cart ? cart(event.dimension, id) : nullptr;
                // A later command in the same frozen prefix may already
                // have removed this actor.
                if (image && image->id == id && image->leash_body())
                    result.leashes.insert_or_assign(std::pair{event.dimension, id}, *image);
            }
            if ((visit || trade) && event.kind == TraceKind::command_applied) {
                const auto buyer = visit ? visit->player : trade->player;
                const auto id = visit ? visit->target : trade->target;
                const auto it = inventories.find(buyer);
                if (it == inventories.end()) throw std::logic_error("missing frozen customer");
                result.trades.insert_or_assign(buyer, it->second.merchant.read());
                if (visit || trade->action != PlayerMerchant::Action::close) {
                    const auto* image = cart ? cart(event.dimension, id) : nullptr;
                    if (!image || (!image->village_family() && !image->merchant_actor()) || image->id != id)
                        throw std::logic_error("missing frozen seller");
                    result.sellers.insert_or_assign(std::pair{event.dimension, id}, *image);
                }
            }
            if (event.kind == TraceKind::merchant_closed) {
                const PlayerKey buyer{event.a, event.b};
                const auto it = inventories.find(buyer);
                if (it == inventories.end()) throw std::logic_error("missing frozen refund");
                result.trades.insert_or_assign(buyer, it->second.merchant.read());
            }
            if ((visit || trade || (released && std::holds_alternative<PlayerMove>(input->body))) &&
                event.kind == TraceKind::entity_spawned) {
                const auto it = appearances.find({event.dimension, {event.a}});
                if (it == appearances.end() || it->second.id.value != event.a ||
                    (!it->second.village_family() && it->second.kind != gameplay::EntityKind::experience_orb &&
                     it->second.kind != gameplay::EntityKind::item))
                    throw std::logic_error("invalid frozen trade birth");
                result.trade_births.push_back(birth(i, it->second));
            }
            const auto* mount = std::get_if<PlayerMount>(&input->body);
            const bool horse = event.kind == TraceKind::mount_board || event.kind == TraceKind::mount_leave ||
                               event.kind == TraceKind::mount_equipment || event.kind == TraceKind::mount_open ||
                               event.kind == TraceKind::pack_slot || event.kind == TraceKind::pack_chest;
            const auto* action = std::get_if<PlayerCart>(&input->body);
            const auto* boat = std::get_if<PlayerBoat>(&input->body);
            const bool launch = boat && boat->action == PlayerBoat::Action::place;
            const auto* click = std::get_if<ContainerClick>(&input->body);
            const auto* close = std::get_if<CloseContainer>(&input->body);
            const bool placing = use && use->cart_only;
            const auto* edit = std::get_if<EditCommandBlock>(&input->body);
            const bool linked = leashing.contains(event.key.root);
            if (linked && event.kind == TraceKind::entity_spawned &&
                event.c == std::to_underlying(gameplay::EntityKind::item)) {
                const std::pair target{event.dimension, EntityId{event.a}};
                const auto it = appearances.find(target);
                if (it == appearances.end() || it->second.kind != gameplay::EntityKind::item ||
                    it->second.id.value != event.a ||
                    it->second.item().stack != ItemStack{gameplay::items::lead, 1} ||
                    !result.lead_drops.emplace(target, it->second).second)
                    throw std::logic_error("invalid frozen lead drop");
            }
            const bool mobile = placing || action || (boat && !linked) || (edit && edit->cart.value) || (click && click->cart.value) ||
                                (close && close->cart.value);
            if (event.kind == TraceKind::mount_equipment && event.b <= 1 && !event.c &&
                std::holds_alternative<PlayerUseAnimal>(input->body)) unfastened.insert(event.key.root);
            if ((mobile || unfastened.contains(event.key.root)) && event.kind == TraceKind::entity_spawned) {
                const auto it = appearances.find({event.dimension, {event.a}});
                if (it == appearances.end() || it->second.id.value != event.a ||
                    it->second.kind != (launch ? gameplay::EntityKind::boat :
                                        placing ? gameplay::EntityKind::minecart : gameplay::EntityKind::item))
                    throw std::logic_error("invalid frozen minecart birth");
                result.cart_births.push_back(it->second);
            }
            const bool detached = event.kind == TraceKind::boat_leave || event.kind == TraceKind::boat_release;
            if (cart && (mobile || detached || mount || horse)) {
                EntityId id{};
                if (detached || horse) id = {event.a};
                if ((placing || launch) && event.kind == TraceKind::entity_spawned) id = {event.a};
                if (event.kind == TraceKind::command_applied) {
                    if (action) id = action->target;
                    if (boat) id = boat->target;
                    if (mount) id = mount->target;
                    if (edit) id = edit->cart;
                    if (click) id = click->cart;
                }
                if (event.kind == TraceKind::boat_board || event.kind == TraceKind::boat_leave ||
                    event.kind == TraceKind::mount_board || event.kind == TraceKind::mount_leave) {
                    const PlayerKey key{event.b, event.c};
                    const auto it = inventories.find(key);
                    if (it == inventories.end() || !it->second.avatar)
                        throw std::logic_error("missing frozen rider");
                    result.riders.try_emplace(key, *it->second.avatar);
                }
                if (event.kind == TraceKind::boat_release) {
                    const EntityId passenger{event.b};
                    if (const auto* body = cart(event.dimension, passenger))
                        result.passengers.try_emplace(std::pair{event.dimension, passenger}, *body);
                }
                if (id.value && !result.carts.contains({event.dimension, id})) {
                    const auto* entity = cart(event.dimension, id);
                    if (entity && (entity->kind == gameplay::EntityKind::minecart || entity->kind == gameplay::EntityKind::boat ||
                                   gameplay::detail::mounts::rideable(entity->kind)))
                        result.carts.emplace(std::pair{event.dimension, id}, *entity);
                }
            }
        }
        if (block_entity && input) {
            const auto cell = std::pair{event.dimension, event.pos};
            std::optional<gameplay::BlockState> state;
            if (event.kind == contracts::TraceKind::block_changed &&
                (event.b & 255) == std::to_underlying(gameplay::BlockType::other)) {
                if (auto decoded = gameplay::BlockState::decode(static_cast<std::uint32_t>(event.b))) state = *decoded;
            }
            // A later edit may already have removed this block.
            if (event.kind == contracts::TraceKind::campfire_slot || (state && gameplay::is_campfire(*state))) {
                if (!result.campfires.contains(cell)) {
                    const auto* be = block_entity(cell.first, cell.second);
                    if (be && be->campfire) result.campfires.emplace(cell, be->slots);
                }
            } else if (state && gameplay::is_banner(*state)) {
                if (!result.banners.contains(cell)) {
                    const auto* be = block_entity(cell.first, cell.second);
                    if (be) result.banners.emplace(cell, be->saved);
                }
            } else if (event.kind == contracts::TraceKind::sign_text || (state && gameplay::is_sign(*state))) {
                if (!result.signs.contains(cell)) {
                    const auto* be = block_entity(cell.first, cell.second);
                    if (be && be->sign) result.signs.emplace(cell, be->sign);
                }
            } else if (state && gameplay::conduit::block(*state) && !result.conduits.contains(cell)) {
                const auto* be = block_entity(cell.first, cell.second);
                if (be && be->conduit) result.conduits.emplace(cell, be->conduit->target);
            } else if ((event.kind == contracts::TraceKind::brush_update || (state && gameplay::brushable(*state))) &&
                       !result.excavations.contains(cell)) {
                const auto* be = block_entity(cell.first, cell.second);
                if (be && be->treasure) result.excavations.emplace(cell, be->treasure);
            } else if ((event.kind == contracts::TraceKind::trial_update || (state && gameplay::trial_cell::block(*state))) &&
                       !result.trials.contains(cell)) {
                const auto* be = block_entity(cell.first, cell.second);
                if (be && be->trial) result.trials.emplace(cell, be->trial);
            }
        }
        if (input && event.kind == contracts::TraceKind::command_applied) {
            if (const auto* journal = std::get_if<contracts::KnowRecipes>(&input->body); journal && journal->journal) {
                const auto it = inventories.find(journal->player);
                if (it != inventories.end()) result.journals[journal->player] = it->second.knowledge;
            }
            if (const auto* grant = std::get_if<contracts::KnowRecipes>(&input->body);
                grant && grant->known && !grant->replace && !grant->recipes.empty()) {
                auto& indices = result.recipe_grants[grant->player];
                indices.insert(indices.end(), grant->recipes.begin(), grant->recipes.end());
            }
        }
        if (input && event.kind == contracts::TraceKind::entity_spawned &&
            event.c == std::to_underlying(gameplay::EntityKind::item)) {
            if (const auto* use = std::get_if<contracts::PlayerUse>(&input->body); use && use->block_only()) {
                const auto it = appearances.find({event.dimension, {event.a}});
                if (it == appearances.end() || it->second.kind != gameplay::EntityKind::item ||
                    it->second.id.value != event.a)
                    throw std::logic_error("inconsistent frozen block interaction drop");
                result.block_use_drops.push_back(it->second);
            }
        }
        if (input && event.kind == contracts::TraceKind::command_applied) {
            const auto* action = std::get_if<contracts::PlayerStatistic>(&input->body);
            if (action && action->action == contracts::StatisticAction::death_screen) {
                const auto it = inventories.find(action->player);
                if (it == inventories.end() || !it->second.avatar || !it->second.avatar->living.dead ||
                    !result.frozen_players.emplace(action->player, it->second).second)
                    throw std::logic_error("invalid frozen death screen");
            }
        }
        if (input && std::holds_alternative<contracts::PlayerFrozenTick>(input->body)) {
            const auto player = std::get<contracts::PlayerFrozenTick>(input->body).player;
            if (event.kind == contracts::TraceKind::command_applied) {
                const auto it = inventories.find(player);
                if (it == inventories.end() || !it->second.avatar ||
                    !result.frozen_players.emplace(player, it->second).second)
                    throw std::logic_error("missing or duplicate frozen player");
            } else if (event.kind == contracts::TraceKind::entity_spawned) {
                const auto it = appearances.find({event.dimension, {event.a}});
                if (it == appearances.end() || it->second.id.value != event.a ||
                    (it->second.kind != gameplay::EntityKind::item &&
                     it->second.kind != gameplay::EntityKind::experience_orb))
                    throw std::logic_error("invalid frozen player drop");
                result.frozen_drops.push_back(birth(i, it->second));
            } else if (event.kind == contracts::TraceKind::death_protection) {
                const auto it = protections.find(event.key);
                if (it == protections.end()) throw std::logic_error("missing frozen protection");
                result.frozen_protections.emplace(*it);
            }
        }
        if (input && std::holds_alternative<contracts::PlayerFishing>(input->body) &&
            event.kind == contracts::TraceKind::entity_spawned) {
            using enum gameplay::EntityKind;
            const auto it = appearances.find({event.dimension, {event.a}});
            if (it == appearances.end() || it->second.id.value != event.a ||
                (it->second.kind != fishing_bobber && it->second.kind != item && it->second.kind != experience_orb) ||
                std::to_underlying(it->second.kind) != event.c || gameplay::entity_payload(it->second) != event.b)
                throw std::logic_error("inconsistent frozen fishing appearance");
            // Fishing receipts keep the orb as it was before that draw. Their
            // reader repeats the draw to check the motion.
            result.fishing_entities.push_back(it->second);
        }
        if (input && std::holds_alternative<contracts::PlayerSpinTick>(input->body)) {
            if (event.kind == contracts::TraceKind::player_strike) {
                const contracts::PlayerKey victim{event.a, event.b};
                const auto it = inventories.find(victim);
                if (it == inventories.end() || !it->second.avatar)
                    throw std::logic_error("missing frozen Riptide victim");
                const auto& a = *it->second.avatar;
                result.spin_vitals[victim] = {a.living.health, a.living.absorption, a.food, a.saturation};
            } else if (event.kind == contracts::TraceKind::entity_spawned) {
                const auto it = appearances.find({event.dimension, {event.a}});
                if (it == appearances.end() || it->second.id.value != event.a ||
                    (it->second.kind != gameplay::EntityKind::item &&
                     it->second.kind != gameplay::EntityKind::experience_orb) ||
                    std::to_underlying(it->second.kind) != event.c)
                    throw std::logic_error("inconsistent frozen Riptide drop");
                result.spin_drops.push_back(birth(i, it->second));
            }
        }
        const bool shot = event.kind == contracts::TraceKind::crossbow_shot_sound;
        if (shot || contracts::bundle_use_data(event) == contracts::BundleUse::drop) {
            if (i + 1 == result.events.size()) throw std::logic_error("missing frozen spawn");
            const auto& next = result.events[i + 1];
            auto expected = event.key;
            ++expected.seq;
            const auto it = appearances.find({event.dimension, {next.a}});
            using gameplay::EntityKind;
            const auto kind = shot && next.c == std::to_underlying(EntityKind::firework_rocket)
                ? EntityKind::firework_rocket : shot ? EntityKind::arrow : EntityKind::item;
            if (next.key != expected || next.dimension != event.dimension ||
                next.kind != contracts::TraceKind::entity_spawned || it == appearances.end() ||
                next.c != std::to_underlying(kind) || it->second.kind != kind ||
                it->second.id.value != next.a || (shot && event.a != next.a))
                throw std::logic_error("inconsistent frozen spawn");
            (shot ? result.crossbow_projectiles : result.bundle_drops).push_back(it->second);
        }
        if (event.kind == contracts::TraceKind::fish_captured || event.kind == contracts::TraceKind::fish_released ||
            event.kind == contracts::TraceKind::axolotl_captured || event.kind == contracts::TraceKind::tadpole_captured) {
            // A full hand can overflow on capture. On release a replaced
            // block can drop items before the fish exists. One action owns
            // this whole root, so copy its immutable births in that order.
            const auto same = [&](const auto& record) {
                return record.key.root == event.key.root && record.key.phase == contracts::Phase::commands &&
                       record.key.tick == target && record.dimension == event.dimension;
            };
            if (!same(event)) throw std::logic_error("invalid frozen fish bucket root");
            auto first = i;
            while (first && same(result.events[first - 1])) --first;
            for (auto j = first; j < result.events.size() && same(result.events[j]); ++j) {
                const auto& birth = result.events[j];
                if (birth.kind != contracts::TraceKind::entity_spawned) continue;
                const auto found = appearances.find({birth.dimension, {birth.a}});
                if (found == appearances.end() || found->second.id.value != birth.a ||
                    std::to_underlying(found->second.kind) != birth.c ||
                    (found->second.kind != gameplay::EntityKind::item && !found->second.fish_family() &&
                     !gameplay::bucket_amphibian(found->second.kind)))
                    throw std::logic_error("inconsistent frozen fish bucket appearance");
                result.fish_bucket_spawns.push_back(found->second);
            }
        }
        if (event.kind == contracts::TraceKind::entity_spawned &&
            event.c == std::to_underlying(gameplay::EntityKind::firework_rocket) &&
            (!i || result.events[i - 1].kind != contracts::TraceKind::crossbow_shot_sound)) {
            const auto it = appearances.find({event.dimension, {event.a}});
            if (it == appearances.end() || it->second.kind != gameplay::EntityKind::firework_rocket ||
                it->second.id.value != event.a || it->second.rocket().angled)
                throw std::logic_error("inconsistent frozen hand firework");
            result.hand_fireworks.push_back(it->second);
        }
        if (event.kind == contracts::TraceKind::entity_spawned &&
            event.c == std::to_underlying(gameplay::EntityKind::trident)) {
            const auto it = appearances.find({event.dimension, {event.a}});
            if (it == appearances.end() || it->second.kind != gameplay::EntityKind::trident ||
                it->second.id.value != event.a)
                throw std::logic_error("inconsistent frozen trident");
            result.thrown_tridents.push_back(it->second);
        }
        if (event.kind != contracts::TraceKind::player_slot_changed) continue;
        const auto slot = event.c >> 48;
        if (slot <= contracts::player_slots)
            touched.emplace(contracts::PlayerKey{event.a, event.b}, static_cast<std::uint8_t>(slot));
    }
    // The world may hold many offline players. Look up only the hands
    // that could have started or advanced Riptide in these commands.
    for (const auto& input : admitted) {
        const auto* spin = std::get_if<contracts::PlayerSpinTick>(&input.body);
        const auto* release = std::get_if<contracts::PlayerTrident>(&input.body);
        if (!spin && !release) continue;
        const auto key = spin ? spin->player : release->player;
        const auto it = inventories.find(key);
        if (it != inventories.end() && it->second.avatar && it->second.avatar->spin_ticks)
            result.active_spins.emplace(key, it->second.avatar->spin_ticks);
    }
    // Report only the granted recipes present in the final inventory.
    // A request alone is insufficient evidence of the resulting state.
    for (auto& [key, indices] : result.recipe_grants) {
        std::ranges::sort(indices);
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        const auto it = inventories.find(key);
        if (it == inventories.end()) indices.clear();
        else {
            const auto& known = it->second.known_crafting;
            std::erase_if(indices, [&](auto id) { return !std::ranges::binary_search(known, id); });
        }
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
    for (const auto& [target, image] : result.carts) {
        if (gameplay::detail::mounts::rideable(image.kind)) {
            for (const auto key : gameplay::detail::mounts::passengers(image)) {
                if (key == contracts::PlayerKey{}) continue;
                const auto it = inventories.find(key);
                if (it == inventories.end() || !it->second.avatar) throw std::logic_error("missing frozen rider");
                result.riders.try_emplace(key, *it->second.avatar);
            }
            continue;
        }
        if (!image.is_vehicle()) continue;
        for (const auto& seat : image.vehicle_ride().read().seats) {
            if (seat.creature.value) {
                const auto* body = cart(target.first, seat.creature);
                if (!body) throw std::logic_error("missing frozen passenger");
                result.passengers.try_emplace(std::pair{target.first, seat.creature}, *body);
            } else if (seat.player != contracts::PlayerKey{}) {
                const auto it = inventories.find(seat.player);
                if (it == inventories.end() || !it->second.avatar)
                    throw std::logic_error("missing frozen passenger");
                result.riders.try_emplace(seat.player, *it->second.avatar);
            }
        }
    }
    return result;
}

} // namespace circuit::runtime
