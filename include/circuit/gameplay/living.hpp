// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/world_operation.hpp>
#include <circuit/contracts/waypoint.hpp>
#include <circuit/gameplay/actor_state.hpp>
#include <circuit/gameplay/entity_tags.hpp>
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
// A modifier that an item with its own attribute_modifiers component gives
// in an equipment slot, since the last turn that looked at the slots. An id
// counts once for an attribute: a later item with the same id silences the
// earlier one, and taking either off ends both (survival/modifiers_worn).
struct WornModifier {
    equipment::Slot slot{};
    attributes::Attribute attribute{};
    attributes::Modifier modifier;
    bool silent{};
    bool operator==(const WornModifier&) const = default;
};

struct LivingState {
    float health{20.0f}, absorption{};
    std::int32_t fire_ticks{damage::not_burning}, air{damage::max_air}, frozen_ticks{}, hurt_cooldown{};
    float last_hurt{};
    std::uint64_t ticks_alive{};
    bool dead{};
    std::vector<effects::Effect> effects; // ascending id, including hidden levels
    std::vector<WornModifier> worn;       // in the order they were added
    contracts::SavedAttributes attributes; // bases and modifiers of commands
    static constexpr std::size_t max_worn = 1024;
    [[nodiscard]] bool keeps_attributes() const noexcept { return !worn.empty() || !attributes.empty(); }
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

// Inertial velocity is distinct from accepted client displacements.
// The wear clock advances on player turns, including frozen turns.
struct GlideState {
    contracts::Vec3 motion{};
    std::uint8_t wear_ticks{};
    bool operator==(const GlideState&) const = default;
};

// Equipment location changes are sampled by occupied cell. An
// unchanged pair of boots must not replace newly placed water twice.
struct FootstepState {
    contracts::BlockPos cell{};
    std::uint8_t frost{};
    std::uint8_t soul{};
    bool traction{};
    [[nodiscard]] bool active() const noexcept { return frost || soul; }
    [[nodiscard]] bool valid() const noexcept {
        return active() ? contracts::within_border(cell) && cell.y >= -4096 && cell.y <= 4096 &&
                          (!traction || soul) : !traction && cell == contracts::BlockPos{};
    }
    bool operator==(const FootstepState&) const = default;
};

// Turns after which a client that never said it has loaded counts as loaded
// (both official servers, travel/loading).
inline constexpr std::uint8_t client_loading_turns = contracts::ClientLoading::longest;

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
    // Last accepted step, independent of the full path through this tick.
    // The server retains this across ticks when no positions are submitted.
    contracts::Vec3 recent_motion{};
    // Server-side vertical inertia between position packets, independent
    // of the client's last step. Zero also covers legacy saves and rest.
    double vertical_motion{};
    // Initial Riptide impulse, consumed by the first spin turn. This is
    // separate from the client's reported position and movement history.
    contracts::Vec3 spin_motion{};
    std::uint8_t spin_ticks{}, spin_slot{};
    contracts::ItemStack spin_weapon{};
    std::optional<GlideState> glide{};
    // Movement accumulates between accepted positions, including those
    // sent before a listener is placed. A session transfer starts fresh.
    struct Stride {
        float distance{};
        std::int32_t next{1};
        bool wet{};
        [[nodiscard]] bool active() const noexcept { return distance != 0 || next != 1 || wet; }
        bool operator==(const Stride&) const = default;
    } stride{};
    FootstepState footsteps{};
    ActorState<contracts::LocatorSettings> locator{};
    EntityTags labels{}; // command tags
    // Turns left in which nothing harms the player, because their client has
    // not loaded the surroundings. Only a live session starts them.
    std::uint8_t loading{};
    [[nodiscard]] bool has_motion_data() const noexcept {
        return recent_motion != contracts::Vec3{} || vertical_motion != 0 || spin_ticks != 0 || spin_motion != contracts::Vec3{} ||
               glide.has_value();
    }
    void clear_motion() noexcept {
        recent_motion = {};
        vertical_motion = 0;
        spin_motion = {};
        spin_ticks = spin_slot = 0;
        spin_weapon = {};
        glide.reset();
        stride = {};
        footsteps = {};
    }
    [[nodiscard]] bool has_sleep_data() const noexcept { return sleeping_at.has_value() || sleep_timer != 0; }
    [[nodiscard]] bool has_travel_data() const noexcept {
        return portal.active() || last_death.has_value() || respawn.has_value() || awaiting_credits || seen_credits ||
               has_sleep_data();
    }
    // Local runtime identity in this avatar's dimension, or zero on foot.
    contracts::EntityId vehicle{};
    bool operator==(const PlayerAvatar&) const = default;
};

enum class Harm : std::uint8_t {
    fall, void_, starve, kill, magic, wither, in_fire, soul_fire, on_fire, lava, hot_floor, drown, in_wall, cactus, freeze,
    sweet_berry_bush, player_attack, thorns, bad_respawn_point, arrow, ender_pearl, mob_attack, fireworks, trident, lightning_bolt,
    fly_into_wall, player_explosion, explosion, sonic_boom, fireball, unattributed_fireball, dragon_breath, wind_charge, spit,
    wither_skull, mob_projectile, guardian_ray,
    // Most of these are reached only through the damage command.
    generic, cramming, campfire, outside_border, dry_out, stalagmite, falling_anvil, falling_block, falling_stalactite,
    sting, thrown, mace_smash,
    // The same types as projectiles, blasts and attackers use, when the
    // command names none of them. No other event accompanies these.
    bare_arrow, bare_bad_respawn_point, bare_dragon_breath, bare_ender_pearl, bare_explosion, bare_fireball,
    bare_fireworks, bare_indirect_magic, bare_mob_attack, bare_mob_attack_no_aggro, bare_mob_projectile,
    bare_player_attack, bare_player_explosion, bare_sonic_boom, bare_spit, bare_thorns, bare_trident,
    bare_unattributed_fireball, bare_wind_charge, bare_wither_skull
};
inline constexpr std::uint8_t harm_count = 69;

struct GameData;

namespace living {

using Equipment = std::array<contracts::ItemStack, equipment::slot_count>;
// What the items themselves give to an attribute, in the order of the slots.
[[nodiscard]] std::vector<attributes::Modifier> worn_modifiers(const Equipment&, attributes::Attribute, const GameData*);
[[nodiscard]] Equipment equipped(std::span<const contracts::ItemStack> inventory, std::uint8_t held);
[[nodiscard]] double attribute(const LivingState&, attributes::Attribute, const Equipment& = {},
                               bool creative = false, bool sprinting = false);
// A modifier of a saved list by the name that the instances use.
[[nodiscard]] std::string modifier_name(std::string_view id);
void add_saved(const LivingState&, attributes::Instance&);
// What a death leaves of the saved attributes.
[[nodiscard]] contracts::SavedAttributes bases_only(const contracts::SavedAttributes&);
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
    damage::Change armor_adjustment{};
};

// Award units come from the individual damage operations. Health lost
// stays capped to the life available before the hit.
struct DamageStatistics {
    std::int32_t taken{}, absorbed{}, resisted{};
    void include(const DamageStatistics&) noexcept;
    bool operator==(const DamageStatistics&) const = default;
};
[[nodiscard]] std::int32_t damage_units(float amount) noexcept;

struct Hit {
    bool applied{}, fresh{}, lethal{};
    float health_lost{}, absorbed{}, exhaustion{};
    std::int32_t armor_wear{}; // before enchantments, for the owner to apply to its slots
    bool fire{};
    DamageStatistics statistics{};
    std::int32_t helmet_wear{}; // of the helmet alone, before that of all armor
    bool operator==(const Hit&) const = default;
};

[[nodiscard]] std::string_view damage_rule(Harm) noexcept; // empty for an unconditional cause
[[nodiscard]] bool fiery(Harm) noexcept;
[[nodiscard]] Hit hurt(LivingState&, Harm, float amount, const Equipment& = {}, Defense = {});

// Call begin_tick before environmental damage, then tick_effects before
// hunger. At tick end clamp to the new maxima after all modifier changes.
void begin_tick(LivingState&);
// A shield stopped a hit. It starts the clock that spares from further hits
// as if it had hurt by nothing. False inside a clock that runs already: the
// shield wears, but nobody hears of it (survival/guards).
bool block(LivingState&);
struct EffectTick {
    float exhaustion{};
    std::int32_t nutrition{};
    std::optional<Harm> death;
    std::optional<Harm> fresh;
    DamageStatistics statistics{};
};
[[nodiscard]] EffectTick tick_effects(LivingState&, Defense = {});
// An owner with damage-type-specific protection can supply each cause.
[[nodiscard]] EffectTick tick_effects(LivingState&, Defense magic, Defense wither);
void finish_tick(LivingState&);

} // namespace living
} // namespace circuit::gameplay
