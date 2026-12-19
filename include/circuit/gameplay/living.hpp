// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// Save the causes of attribute changes. Slot contents belong to the owner's
// inventory. The current modifiers and effective attributes are derived.
struct LivingState {
    float health{20.0f}, absorption{};
    std::int32_t fire_ticks{damage::not_burning}, air{damage::max_air}, frozen_ticks{}, hurt_cooldown{};
    float last_hurt{};
    std::uint64_t ticks_alive{};
    bool dead{};
    std::vector<effects::Effect> effects; // ascending id, including hidden levels
    bool operator==(const LivingState&) const = default;
};

// Presence determines whether a player is in the world. The avatar keeps
// their last location and the counters needed to continue after a restore.
// A contact sampled at the end of an avatar turn is consumed at the
// following turn. The charging delay survives a short break in contact.
struct PlayerPortalState {
    static constexpr std::uint8_t cooldown_ticks = 10;
    std::int32_t charge{};
    std::uint8_t cooldown{};
    std::optional<contracts::BlockPos> nether_entry{};
    bool end_entry{};
    [[nodiscard]] bool active() const noexcept { return charge || cooldown || nether_entry || end_entry; }
    [[nodiscard]] bool valid(contracts::DimensionId dimension) const noexcept;
    bool operator==(const PlayerPortalState&) const = default;
};

struct DeathLocation {
    contracts::DimensionId dimension{};
    contracts::BlockPos position{};
    bool operator==(const DeathLocation&) const = default;
};

struct RespawnPoint {
    contracts::DimensionId dimension{};
    contracts::BlockPos position{};
    float angle{};
    bool forced{};
    bool operator==(const RespawnPoint&) const = default;
};

struct PlayerAvatar {
    LivingState living;
    contracts::DimensionId dimension{contracts::DimensionId::overworld};
    contracts::Vec3 position;
    float yaw{}, pitch{};
    std::uint8_t game_mode{1}, held{};
    bool on_ground{}, sprinting{};
    double fall_distance{};
    std::int32_t food{20};
    float saturation{5.0f}, exhaustion{};
    std::int32_t food_timer{};
    PlayerPortalState portal{};
    std::optional<DeathLocation> last_death{};
    bool awaiting_credits{}, seen_credits{};
    std::optional<RespawnPoint> respawn{};
    std::optional<contracts::BlockPos> sleeping_at{};
    std::uint8_t sleep_timer{};
    [[nodiscard]] bool has_sleep_data() const noexcept { return sleeping_at.has_value() || sleep_timer != 0; }
    [[nodiscard]] bool has_travel_data() const noexcept {
        return portal.active() || last_death.has_value() || respawn.has_value() || awaiting_credits || seen_credits ||
               has_sleep_data();
    }
    bool operator==(const PlayerAvatar&) const = default;
};

enum class Harm : std::uint8_t {
    fall, void_, starve, kill, magic, wither, in_fire, soul_fire, on_fire, lava, hot_floor, drown, in_wall, cactus, freeze,
    sweet_berry_bush, player_attack, thorns, bad_respawn_point, arrow, ender_pearl, mob_attack
};
inline constexpr std::uint8_t harm_count = 22;

namespace living {

using Equipment = std::array<contracts::ItemStack, equipment::slot_count>;
[[nodiscard]] Equipment equipped(std::span<const contracts::ItemStack> inventory, std::uint8_t held);
[[nodiscard]] double attribute(const LivingState&, attributes::Attribute, const Equipment& = {},
                               bool creative = false, bool sprinting = false);
[[nodiscard]] std::optional<std::int32_t> amplifier(const LivingState&, std::uint8_t id);
[[nodiscard]] bool valid_effects(const std::vector<effects::Effect>&);
[[nodiscard]] bool valid(const LivingState&);
[[nodiscard]] bool valid(const PlayerAvatar&); // player movement and recovery admit heights from -4096 to 4096

// The return value describes a change to the shown level. A weaker level
// can be saved underneath it even when the shown level did not change.
bool give(LivingState&, std::uint8_t id, effects::Level);
bool clear(LivingState&, std::optional<std::uint8_t> id = {});
void heal(LivingState&, float amount);

struct Defense {
    std::uint8_t game_mode{}; // survival also serves as the unprotected mode of a mob
    bool enabled{true};       // the world's game rule for this cause
    bool immune{};            // resolved by the owner's equipment and enchantments
    float protection{};       // effective enchantment protection for this hit
};

struct Hit {
    bool applied{}, fresh{}, lethal{};
    float health_lost{}, absorbed{}, exhaustion{};
    std::int32_t armor_wear{}; // before enchantments, for the owner to apply to its slots
    bool fire{};
    bool operator==(const Hit&) const = default;
};

[[nodiscard]] std::string_view damage_rule(Harm) noexcept; // empty for an unconditional cause
[[nodiscard]] Hit hurt(LivingState&, Harm, float amount, const Equipment& = {}, Defense = {});

// Call begin_tick before environmental damage, then tick_effects before
// hunger. At tick end clamp to the new maxima after all modifier changes.
void begin_tick(LivingState&);
struct EffectTick {
    float exhaustion{};
    std::int32_t nutrition{};
    std::optional<Harm> death;
    std::optional<Harm> fresh;
};
[[nodiscard]] EffectTick tick_effects(LivingState&, Defense = {});
// An owner with damage-type-specific protection can supply each cause.
[[nodiscard]] EffectTick tick_effects(LivingState&, Defense magic, Defense wither);
void finish_tick(LivingState&);

} // namespace living
} // namespace circuit::gameplay
