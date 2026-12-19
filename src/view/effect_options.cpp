// SPDX-License-Identifier: AGPL-3.0-only
#include "effect_options.hpp"
#include <algorithm>

namespace circuit::server::effect_data {

std::optional<std::int32_t> particle(std::int32_t protocol, std::string_view name) {
    if (!name.starts_with("minecraft:")) return {};
    name.remove_prefix(10);
    // Only keys accepted without options and producing a bare type ID on
    // the corresponding protocol. Cross-checked with PrismarineJS
    // minecraft-data particles.json (MIT). A negative ID is unavailable.
    struct Entry {
        std::string_view key;
        std::int32_t older, newer;
    };
    static constexpr Entry types[]{
        {"angry_villager", 0, 0},
        {"ash", 80, 81},
        {"bubble", 3, 3},
        {"bubble_column_up", 70, 71},
        {"bubble_pop", 68, 69},
        {"campfire_cosy_smoke", 73, 74},
        {"campfire_signal_smoke", 74, 75},
        {"cherry_leaves", 33, 33},
        {"cloud", 4, 4},
        {"composter", 42, 43},
        {"crimson_spore", 81, 82},
        {"crit", 5, 5},
        {"current_down", 69, 70},
        {"damage_indicator", 6, 6},
        {"dolphin", 72, 73},
        {"dragon_breath", 7, 7},
        {"dripping_dripstone_lava", 91, 92},
        {"dripping_dripstone_water", 93, 94},
        {"dripping_honey", 75, 76},
        {"dripping_lava", 8, 8},
        {"dripping_obsidian_tear", 84, 85},
        {"dripping_water", 11, 11},
        {"dust_plume", 103, 104},
        {"effect", 15, 15},
        {"egg_crack", 102, 103},
        {"elder_guardian", 16, 16},
        {"electric_spark", 99, 100},
        {"enchant", 18, 18},
        {"enchanted_hit", 17, 17},
        {"end_rod", 19, 19},
        {"explosion", 22, 22},
        {"explosion_emitter", 21, 21},
        {"falling_dripstone_lava", 92, 93},
        {"falling_dripstone_water", 94, 95},
        {"falling_honey", 76, 77},
        {"falling_lava", 9, 9},
        {"falling_nectar", 78, 79},
        {"falling_obsidian_tear", 85, 86},
        {"falling_spore_blossom", 79, 80},
        {"falling_water", 12, 12},
        {"firefly", -1, 113},
        {"firework", 29, 29},
        {"fishing", 30, 30},
        {"flame", 31, 31},
        {"flash", 40, 41},
        {"glow", 96, 97},
        {"glow_squid_ink", 95, 96},
        {"gust", 23, 23},
        {"gust_emitter_large", 25, 25},
        {"gust_emitter_small", 26, 26},
        {"happy_villager", 41, 42},
        {"heart", 43, 44},
        {"infested", 32, 32},
        {"instant_effect", 44, 45},
        {"item_cobweb", 49, 50},
        {"item_slime", 48, 49},
        {"item_snowball", 50, 51},
        {"landing_honey", 77, 78},
        {"landing_lava", 10, 10},
        {"landing_obsidian_tear", 86, 87},
        {"large_smoke", 51, 52},
        {"lava", 52, 53},
        {"mycelium", 53, 54},
        {"nautilus", 71, 72},
        {"note", 54, 55},
        {"ominous_spawning", 108, 109},
        {"pale_oak_leaves", 34, 34},
        {"poof", 55, 56},
        {"portal", 56, 57},
        {"raid_omen", 109, 110},
        {"rain", 57, 58},
        {"reverse_portal", 87, 88},
        {"scrape", 100, 101},
        {"sculk_charge_pop", 37, 38},
        {"sculk_soul", 35, 36},
        {"small_flame", 89, 90},
        {"small_gust", 24, 24},
        {"smoke", 58, 59},
        {"sneeze", 60, 61},
        {"snowflake", 90, 91},
        {"sonic_boom", 27, 27},
        {"soul", 39, 40},
        {"soul_fire_flame", 38, 39},
        {"spit", 61, 62},
        {"splash", 66, 67},
        {"spore_blossom_air", 83, 84},
        {"squid_ink", 62, 63},
        {"sweep_attack", 63, 64},
        {"totem_of_undying", 64, 65},
        {"trial_omen", 110, 111},
        {"trial_spawner_detection", 104, 105},
        {"trial_spawner_detection_ominous", 105, 106},
        {"underwater", 65, 66},
        {"vault_connection", 106, 107},
        {"warped_spore", 82, 83},
        {"wax_off", 98, 99},
        {"wax_on", 97, 98},
        {"white_ash", 88, 89},
        {"white_smoke", 59, 60},
        {"witch", 67, 68},
    };
    const auto it = std::ranges::lower_bound(types, name, {}, &Entry::key);
    if (it == std::end(types) || it->key != name) return {};
    const auto id = protocol == 772 ? it->newer : it->older;
    if (id < 0) return {};
    return id;
}
} // namespace circuit::server::effect_data
