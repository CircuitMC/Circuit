// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <string_view>

// Ids the official servers list for `/attribute @s ` and `/particle `,
// from their suggestion replies. 1.21.4 lacks the entries marked `later`.
namespace circuit::view::listed {
struct Name {
    std::string_view id;
    bool later{};
};
inline constexpr Name attributes[]{
    {"armor"}, {"armor_toughness"}, {"attack_damage"}, {"attack_knockback"}, {"attack_speed"}, {"block_break_speed"},
    {"block_interaction_range"}, {"burning_time"}, {"camera_distance", true}, {"entity_interaction_range"},
    {"explosion_knockback_resistance"}, {"fall_damage_multiplier"}, {"flying_speed"}, {"follow_range"}, {"gravity"},
    {"jump_strength"}, {"knockback_resistance"}, {"luck"}, {"max_absorption"}, {"max_health"}, {"mining_efficiency"},
    {"movement_efficiency"}, {"movement_speed"}, {"oxygen_bonus"}, {"safe_fall_distance"}, {"scale"},
    {"sneaking_speed"}, {"spawn_reinforcements"}, {"step_height"}, {"submerged_mining_speed"},
    {"sweeping_damage_ratio"}, {"tempt_range"}, {"water_movement_efficiency"}, {"waypoint_receive_range", true},
    {"waypoint_transmit_range", true},
};
inline constexpr Name particles[]{
    {"angry_villager"}, {"ash"}, {"block"}, {"block_crumble"}, {"block_marker"}, {"bubble"}, {"bubble_column_up"},
    {"bubble_pop"}, {"campfire_cosy_smoke"}, {"campfire_signal_smoke"}, {"cherry_leaves"}, {"cloud"}, {"composter"},
    {"crimson_spore"}, {"crit"}, {"current_down"}, {"damage_indicator"}, {"dolphin"}, {"dragon_breath"},
    {"dripping_dripstone_lava"}, {"dripping_dripstone_water"}, {"dripping_honey"}, {"dripping_lava"},
    {"dripping_obsidian_tear"}, {"dripping_water"}, {"dust"}, {"dust_color_transition"}, {"dust_pillar"},
    {"dust_plume"}, {"effect"}, {"egg_crack"}, {"elder_guardian"}, {"electric_spark"}, {"enchant"}, {"enchanted_hit"},
    {"end_rod"}, {"entity_effect"}, {"explosion"}, {"explosion_emitter"}, {"falling_dripstone_lava"},
    {"falling_dripstone_water"}, {"falling_dust"}, {"falling_honey"}, {"falling_lava"}, {"falling_nectar"},
    {"falling_obsidian_tear"}, {"falling_spore_blossom"}, {"falling_water"}, {"firefly", true}, {"firework"},
    {"fishing"}, {"flame"}, {"flash"}, {"glow"}, {"glow_squid_ink"}, {"gust"}, {"gust_emitter_large"},
    {"gust_emitter_small"}, {"happy_villager"}, {"heart"}, {"infested"}, {"instant_effect"}, {"item"}, {"item_cobweb"},
    {"item_slime"}, {"item_snowball"}, {"landing_honey"}, {"landing_lava"}, {"landing_obsidian_tear"}, {"large_smoke"},
    {"lava"}, {"mycelium"}, {"nautilus"}, {"note"}, {"ominous_spawning"}, {"pale_oak_leaves"}, {"poof"}, {"portal"},
    {"raid_omen"}, {"rain"}, {"reverse_portal"}, {"scrape"}, {"sculk_charge"}, {"sculk_charge_pop"}, {"sculk_soul"},
    {"shriek"}, {"small_flame"}, {"small_gust"}, {"smoke"}, {"sneeze"}, {"snowflake"}, {"sonic_boom"}, {"soul"},
    {"soul_fire_flame"}, {"spit"}, {"splash"}, {"spore_blossom_air"}, {"squid_ink"}, {"sweep_attack"}, {"tinted_leaves",
    true}, {"totem_of_undying"}, {"trail"}, {"trial_omen"}, {"trial_spawner_detection"},
    {"trial_spawner_detection_ominous"}, {"underwater"}, {"vault_connection"}, {"vibration"}, {"warped_spore"},
    {"wax_off"}, {"wax_on"}, {"white_ash"}, {"white_smoke"}, {"witch"},
};
// The blocks after which `/setblock` offers `{`: the names ending in these
// words and the ones below.
inline constexpr std::string_view data_block_endings[]{"_sign", "_banner", "_bed", "shulker_box", "_head", "_skull", "campfire", "command_block"};
inline constexpr std::string_view data_blocks[]{
    "barrel", "beacon", "bee_nest", "beehive", "bell", "blast_furnace", "brewing_stand", "calibrated_sculk_sensor",
    "chest", "chiseled_bookshelf", "comparator", "conduit", "crafter", "creaking_heart", "daylight_detector",
    "decorated_pot", "dispenser", "dropper", "enchanting_table", "end_gateway", "end_portal", "ender_chest", "furnace",
    "hopper", "jigsaw", "jukebox", "lectern", "moving_piston", "sculk_catalyst", "sculk_sensor", "sculk_shrieker",
    "smoker", "spawner", "structure_block", "suspicious_gravel", "suspicious_sand", "test_block", "test_instance_block",
    "trapped_chest", "trial_spawner", "vault",
};
} // namespace circuit::view::listed
