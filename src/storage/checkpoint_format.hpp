// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace circuit::storage::detail {

constexpr std::int32_t first_entity_kind_format = 13;
constexpr std::int32_t first_sequence_format = 24;
constexpr std::int32_t legacy_format = 53;
constexpr std::int32_t identity_format = 54;
constexpr std::int32_t player_format = 55;
constexpr std::int32_t rotation_format = 56;
constexpr std::int32_t sparse_sequence_format = 57;
constexpr std::int32_t animal_format = 58;
constexpr std::int32_t summoned_items_format = 59;
constexpr std::int32_t pending_hoppers_format = 60;
constexpr std::int32_t feeding_format = 61;
constexpr std::int32_t item_portals_format = 62;
constexpr std::int32_t cow_activity_format = 63;
constexpr std::int32_t item_no_gravity_format = 64;
constexpr std::int32_t item_return_format = 65;
constexpr std::int32_t tick_targets_format = 66;
constexpr std::int32_t scoreboard_format = 67;
constexpr std::int32_t bossbars_format = 68;
constexpr std::int32_t mobile_cows_format = 69;
constexpr std::int32_t boss_order_format = 70;
constexpr std::int32_t sheep_activity_format = 71;
constexpr std::int32_t chicken_activity_format = 72;
constexpr std::int32_t nether_items_format = 73;
constexpr std::int32_t animal_injuries_format = 74;
constexpr std::int32_t column_biomes_format = 75;
constexpr std::int32_t walking_injuries_format = 76;
constexpr std::int32_t avatar_travel_format = 77;
constexpr std::int32_t walking_flock_format = 78;
constexpr std::int32_t pig_format = 79;
constexpr std::int32_t food_follow_format = 80;
constexpr std::int32_t player_spawn_format = 81;
constexpr std::int32_t sheared_format = 82;
constexpr std::int32_t grazing_format = 83;
constexpr std::int32_t player_sleep_format = 84;
constexpr std::int32_t landing_format = 85;
constexpr std::int32_t wild_format = 86;
constexpr std::int32_t spawner_format = 87;
// The avatar payload already has a mode byte. Older readers must reject
// the snapshot instead of mistaking an adventure player for a corrupt one.
constexpr std::int32_t adventure_format = 88;
constexpr std::int32_t default_mode_format = 89;
constexpr std::int32_t player_arrow_format = 90;
constexpr std::int32_t arrow_injury_format = 91;
constexpr std::int32_t arrow_fire_format = 92;
constexpr std::int32_t arrow_ammo_format = 93;
constexpr std::int32_t fixed_wound_format = 94;
constexpr std::int32_t animal_effect_format = 95;
constexpr std::int32_t item_owner_format = 96;
constexpr std::int32_t animal_fraction_format = 97;
constexpr std::int32_t wool_color_format = 98;
constexpr std::int32_t snowball_format = 99;
constexpr std::int32_t snow_contact_format = 100;
constexpr std::int32_t egg_format = 101;
constexpr std::int32_t chicken_data_format = 102;
constexpr std::int32_t animal_levels_format = 103;
constexpr std::int32_t bottle_format = 104;
constexpr std::int32_t pearl_format = 105;
constexpr std::int32_t saved_pearls_format = 106;
constexpr std::int32_t endermite_format = 107;
constexpr std::int32_t command_storage_format = 108;
constexpr std::int32_t endermite_activity_format = 109;
constexpr std::int32_t farm_variant_format = 110;
constexpr std::int32_t splash_format = 111;
constexpr std::int32_t splash_effect_format = 112;
constexpr std::int32_t inhabited_time_format = 113;
constexpr std::int32_t player_credit_format = 114;
constexpr std::int32_t creature_fire_format = 115;
constexpr std::int32_t restored_hurt_format = 116;
constexpr std::int32_t animal_attacker_format = 117;
constexpr std::int32_t animal_profile_format = 118;
constexpr std::int32_t animal_traits_format = 119;
constexpr std::int32_t animal_names_format = 120;
constexpr std::int32_t endermite_traits_format = 121;
constexpr std::int32_t creature_air_format = 122;
constexpr std::int32_t fluid_targets_format = 123;

// Version gates use the base beneath the optional markers.
// Migration proofs must match the outermost version.
struct CheckpointFormat {
    std::int32_t base{};
    bool rotations{};
    bool sparse_sequences{};
    bool animals{};
    bool summoned_items{};
    bool pending_hoppers{};
    bool feeding{};
    bool item_portals{};
    bool cow_activity{};
    bool item_no_gravity{};
    bool item_return{};
    bool tick_targets{};
    bool scoreboard{};
    bool bossbars{};
    bool mobile_cows{};
    bool boss_order{};
    bool sheep_activity{};
    bool chicken_activity{};
    bool nether_items{};
    bool animal_injuries{};
    bool column_biomes{};
    bool walking_injuries{};
    bool avatar_travel{};
    bool walking_flock{};
    bool pigs{};
    bool food_follow{};
    bool player_spawn{};
    bool sheared{};
    bool grazing{};
    bool player_sleep{};
    bool landing{};
    bool wild{};
    bool spawners{};
    bool adventure{};
    bool default_mode{};
    bool player_arrows{};
    bool arrow_injuries{};
    bool arrow_fire{};
    bool arrow_ammo{};
    bool fixed_wounds{};
    bool animal_effects{};
    bool item_owners{};
    bool animal_fractions{};
    bool wool_colors{};
    bool snowballs{};
    bool snow_contact{};
    bool eggs{};
    bool chicken_data{};
    bool animal_levels{};
    bool bottles{};
    bool pearls{};
    bool saved_pearls{};
    bool endermites{};
    bool command_storage{};
    bool endermite_activity{};
    bool farm_variants{};
    bool splashes{};
    bool splash_effects{};
    bool inhabited_time{};
    bool player_credit{};
    bool creature_fire{};
    bool restored_hurt{};
    bool animal_attacker{};
    bool animal_profile{};
    bool animal_traits{};
    bool animal_names{};
    bool endermite_traits{};
    bool creature_air{};
    bool fluid_targets{};
    [[nodiscard]] bool extended() const {
        return rotations || sparse_sequences || animals || summoned_items || pending_hoppers || feeding
            || item_portals || cow_activity || item_no_gravity || item_return || tick_targets || scoreboard || bossbars || mobile_cows
            || boss_order || sheep_activity || chicken_activity || nether_items || animal_injuries || column_biomes || walking_injuries || avatar_travel || walking_flock || pigs || food_follow || player_spawn || sheared || grazing || player_sleep || landing || wild || spawners || adventure || default_mode || player_arrows || arrow_injuries || arrow_fire || arrow_ammo || fixed_wounds || animal_effects || item_owners || animal_fractions || wool_colors || snowballs || snow_contact || eggs || chicken_data || animal_levels || bottles || pearls || saved_pearls || endermites || command_storage || endermite_activity || farm_variants || splashes || splash_effects || inhabited_time || player_credit || creature_fire || restored_hurt || animal_attacker || animal_profile || animal_traits || animal_names || endermite_traits || creature_air || fluid_targets;
    }
    [[nodiscard]] std::int32_t wire() const {
        if (fluid_targets) return fluid_targets_format;
        if (creature_air) return creature_air_format;
        if (endermite_traits) return endermite_traits_format;
        if (animal_names) return animal_names_format;
        if (animal_traits) return animal_traits_format;
        if (animal_profile) return animal_profile_format;
        if (animal_attacker) return animal_attacker_format;
        if (restored_hurt) return restored_hurt_format;
        if (creature_fire) return creature_fire_format;
        if (player_credit) return player_credit_format;
        if (inhabited_time) return inhabited_time_format;
        if (splash_effects) return splash_effect_format;
        if (splashes) return splash_format;
        if (farm_variants) return farm_variant_format;
        if (endermite_activity) return endermite_activity_format;
        if (command_storage) return command_storage_format;
        if (endermites) return endermite_format;
        if (saved_pearls) return saved_pearls_format;
        if (pearls) return pearl_format;
        if (bottles) return bottle_format;
        if (animal_levels) return animal_levels_format;
        if (chicken_data) return chicken_data_format;
        if (eggs) return egg_format;
        if (snow_contact) return snow_contact_format;
        if (snowballs) return snowball_format;
        if (wool_colors) return wool_color_format;
        if (animal_fractions) return animal_fraction_format;
        if (item_owners) return item_owner_format;
        if (animal_effects) return animal_effect_format;
        if (fixed_wounds) return fixed_wound_format;
        if (arrow_ammo) return arrow_ammo_format;
        if (arrow_fire) return arrow_fire_format;
        if (arrow_injuries) return arrow_injury_format;
        if (player_arrows) return player_arrow_format;
        if (default_mode) return default_mode_format;
        if (adventure) return adventure_format;
        if (spawners) return spawner_format;
        if (wild) return wild_format;
        if (landing) return landing_format;
        if (player_sleep) return player_sleep_format;
        if (grazing) return grazing_format;
        if (sheared) return sheared_format;
        if (player_spawn) return player_spawn_format;
        if (food_follow) return food_follow_format;
        if (pigs) return pig_format;
        if (walking_flock) return walking_flock_format;
        if (avatar_travel) return avatar_travel_format;
        if (walking_injuries) return walking_injuries_format;
        if (column_biomes) return column_biomes_format;
        if (animal_injuries) return animal_injuries_format;
        if (nether_items) return nether_items_format;
        if (chicken_activity) return chicken_activity_format;
        if (sheep_activity) return sheep_activity_format;
        if (boss_order) return boss_order_format;
        if (mobile_cows) return mobile_cows_format;
        if (bossbars) return bossbars_format;
        if (scoreboard) return scoreboard_format;
        if (tick_targets) return tick_targets_format;
        if (item_return) return item_return_format;
        if (item_no_gravity) return item_no_gravity_format;
        if (cow_activity) return cow_activity_format;
        if (item_portals) return item_portals_format;
        if (feeding) return feeding_format;
        if (pending_hoppers) return pending_hoppers_format;
        if (summoned_items) return summoned_items_format;
        if (animals) return animal_format;
        if (sparse_sequences) return sparse_sequence_format;
        return rotations ? rotation_format : base;
    }
    [[nodiscard]] bool valid() const {
        if (arrow_ammo && !player_arrows) return false;
        if (wild && !mobile_cows && !walking_flock && !pigs) return false;
        if (fixed_wounds && (!animals || !arrow_injuries)) return false;
        const bool moving = animal_injuries || walking_injuries || walking_flock || pigs;
        if (animal_levels && !eggs && !chicken_activity && !cow_activity && !sheep_activity && !pigs) return false;
        if ((animal_traits || restored_hurt) && !animals) return false;
        if ((creature_air || animal_names || animal_profile || animal_attacker || creature_fire || player_credit || splash_effects) &&
            !animals && !endermites) return false;
        if (farm_variants && !animals) return false;
        if (chicken_data && !chicken_activity) return false;
        if (snow_contact && !animals) return false;
        if (wool_colors && !animals) return false;
        if (animal_fractions && (!animals || (!arrow_injuries && !landing))) return false;
        if (animal_effects && (!animals || (!moving && !fixed_wounds))) return false;
        if (landing && !moving) return false;
        if ((arrow_injuries || arrow_fire) && !moving && !fixed_wounds) return false;
        if (grazing && !sheep_activity) return false;
        if (sheared && !animals) return false;
        if ((player_spawn || player_sleep) && !avatar_travel) return false;
        if (animal_injuries && !cow_activity && !sheep_activity && !chicken_activity) return false;
        if (food_follow && !pigs && !walking_flock && !mobile_cows) return false;
        if (walking_flock && !sheep_activity && !chicken_activity) return false;
        if (walking_injuries && !mobile_cows) return false;
        if (mobile_cows && !cow_activity) return false;
        if ((item_return || nether_items) && !item_portals) return false;
        if ((feeding || cow_activity || sheep_activity || chicken_activity || pigs) && !animals) return false;
        if ((endermite_activity || endermite_traits) && !endermites) return false;
        if (fluid_targets || creature_air || endermite_traits || animal_names || animal_traits || animal_profile || animal_attacker || restored_hurt || creature_fire || player_credit || inhabited_time || splashes || command_storage || endermites || saved_pearls || pearls || bottles || eggs || snowballs || item_owners || arrow_fire || arrow_injuries || player_arrows || default_mode || adventure || spawners || avatar_travel || column_biomes || animals || summoned_items || pending_hoppers || item_portals || item_no_gravity || tick_targets || scoreboard || bossbars || boss_order)
            return base == player_format;
        return base >= (extended() ? legacy_format : 1) && base <= player_format;
    }
};

// Inspect only the magic and version. Never use this as an integrity check.
CheckpointFormat checkpoint_format(std::span<const std::byte> bytes);

} // namespace circuit::storage::detail
