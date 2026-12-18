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
    [[nodiscard]] bool extended() const {
        return rotations || sparse_sequences || animals || summoned_items || pending_hoppers || feeding
            || item_portals || cow_activity || item_no_gravity || item_return || tick_targets || scoreboard || bossbars || mobile_cows
            || boss_order || sheep_activity || chicken_activity || nether_items || animal_injuries || column_biomes || walking_injuries || avatar_travel || walking_flock;
    }
    [[nodiscard]] std::int32_t wire() const {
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
        if (animal_injuries && !cow_activity && !sheep_activity && !chicken_activity) return false;
        if (walking_flock && !sheep_activity && !chicken_activity) return false;
        if (walking_injuries && !mobile_cows) return false;
        if (mobile_cows && !cow_activity) return false;
        if ((item_return || nether_items) && !item_portals) return false;
        if ((feeding || cow_activity || sheep_activity || chicken_activity) && !animals) return false;
        if (avatar_travel || column_biomes || animals || summoned_items || pending_hoppers || item_portals || item_no_gravity || tick_targets || scoreboard || bossbars || boss_order)
            return base == player_format;
        return base >= (extended() ? legacy_format : 1) && base <= player_format;
    }
};

// Inspect only the magic and version. Never use this as an integrity check.
CheckpointFormat checkpoint_format(std::span<const std::byte> bytes);

} // namespace circuit::storage::detail
