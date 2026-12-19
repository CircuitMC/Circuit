// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <string_view>
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/animal_effect_profile.hpp>
#include <circuit/gameplay/animal_name.hpp>
#include <circuit/gameplay/animal_traits.hpp>
#include <circuit/gameplay/endermite_traits.hpp>
#include <circuit/gameplay/bossbar.hpp>
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/gameplay/cow_activity.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/gameplay/weather.hpp>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <variant>
#include <span>
#include <string>
#include <vector>

// Value types for world state shared by the reference oracle and the runtime.
// Storage layout and ordering machinery are executor-specific; these are not.
namespace circuit::gameplay {
using contracts::BlockPos;
using contracts::ChunkPos;
using contracts::EntityId;
using contracts::Vec3;
using contracts::ItemStack;
using contracts::Tick;
using contracts::TickList;

[[nodiscard]] bool is_passive_spawner(BlockState state) noexcept;

struct BlockEntity {
    BlockType kind{};
    std::uint64_t order{}; // Creation order; also the block-entity tick order.
    std::vector<ItemStack> slots;
    std::int16_t cooldown{}; // 0..255, or -1 before the first hopper tick under player rules.
    Tick ticked{};          // Hopper: the last tick it ticked (whether it already ticked this tick).
    std::uint8_t signal{}; // Comparator output, 0-15.
    // Moving piston: the block being moved, ticks of movement completed (0-2),
    // and motion bits (see `Motion`).
    std::uint32_t moving{};
    std::uint8_t progress{};
    std::uint8_t motion{};
    // Furnace: ticks its fuel still burns and the fuel's whole burn time,
    // the input's cooking progress and the time it needs.
    std::int32_t lit_time{}, lit_total{}, cook_time{}, cook_total{};
    // Furnace: the recipes it cooked since a player last took their
    // experience, by recipe id (ascending), and how often.
    std::vector<std::pair<std::string, std::int32_t>> recipes_used{};
    // Chest (and trapped chest): the players viewing it, in the order they
    // opened it (its openers: a trapped chest's power, its lid).
    std::vector<contracts::PlayerKey> viewers{};
    // Brewing stand: lit_time its fuel (the brews it has left), cook_time
    // the ticks its brew still takes and cook_total the item it brews with.
    // Crafter: its disabled slots (bit k: slot k) and the ticks it still
    // shows that it crafted.
    std::uint16_t disabled{};
    std::int32_t crafting_ticks{};
    // Beacon: its pyramid's levels (0-4), its primary and secondary powers
    // (an effect id plus one, 0: none), and whether its beam reached the sky
    // at its last cycle (beacon.cpp).
    std::uint8_t levels{}, primary{}, secondary{};
    bool beam{};
    // Data components of the block entity (a container's custom name), in
    // the item component form of the world's protocol.
    contracts::ComponentPatch components{};
    // Kind `other`: the saved data of a block entity of a block without rules
    // of its own, kept as the target version saves it (network NBT, without
    // the position) and never interpreted.
    contracts::Blob saved{};
    // An active spawner has structured state only. Never interpret an
    // opaque block entity from a previous history as this profile.
    std::optional<contracts::PassiveSpawner> spawner{};
    [[nodiscard]] bool valid_spawner() const;
    bool operator==(const BlockEntity&) const = default;

    [[nodiscard]] static std::int16_t initial_cooldown(BlockType type, const contracts::VersionBundle& bundle) noexcept {
        return type == BlockType::hopper && bundle.rules && contracts::has_player_rules(bundle.rules->id) ? -1 : 0;
    }
    [[nodiscard]] bool valid_cooldown(bool players) const noexcept {
        if (cooldown >= 0) return cooldown <= 255;
        return players && cooldown == -1 && kind == BlockType::hopper && !ticked && slots.size() == 5;
    }
};

// Motion of a moving piston: the facing of the piston that moves it, whether
// the piston is extending, and whether this is the piston's own head or base.
struct Motion {
    contracts::Direction facing{};
    bool extending{};
    bool source{};
    [[nodiscard]] constexpr std::uint8_t pack() const noexcept {
        return static_cast<std::uint8_t>(static_cast<unsigned>(facing) | (extending ? 8u : 0u) | (source ? 16u : 0u));
    }
    static constexpr Motion unpack(std::uint8_t bits) noexcept {
        return {static_cast<contracts::Direction>(bits & 7), (bits & 8) != 0, (bits & 16) != 0};
    }
};

// Circuit capacity: the fastest an entity may move, in blocks per tick on
// each axis; commands and restored states are checked against it.
inline constexpr double max_entity_speed = 64.0;
[[nodiscard]] inline bool valid_velocity(contracts::Vec3 v) noexcept {
    return contracts::finite(v) && std::abs(v.x) <= max_entity_speed && std::abs(v.y) <= max_entity_speed && std::abs(v.z) <= max_entity_speed;
}

// Stable save tags. An entity record can exist before its tick is enabled.
enum class EntityKind : std::uint8_t {
    item = 1, falling_block = 2, primed_tnt = 3, arrow = 4, snowball = 5, minecart = 6, boat = 7, experience_orb = 8,
    chicken = 9, cow = 10, sheep = 11, pig = 12, egg = 13, experience_bottle = 14, ender_pearl = 15,
    endermite = 16, splash = 17,
};
inline constexpr std::uint8_t entity_kind_count = 18; // kinds are 1 to entity_kind_count - 1

[[nodiscard]] constexpr std::optional<contracts::AnimalSpecies> animal_species(EntityKind kind) noexcept {
    switch (kind) {
    case EntityKind::chicken: return contracts::AnimalSpecies::chicken;
    case EntityKind::cow: return contracts::AnimalSpecies::cow;
    case EntityKind::sheep: return contracts::AnimalSpecies::sheep;
    case EntityKind::pig: return contracts::AnimalSpecies::pig;
    default: return std::nullopt;
    }
}

[[nodiscard]] constexpr std::optional<EntityKind> animal_kind(contracts::AnimalSpecies species) noexcept {
    switch (species) {
    case contracts::AnimalSpecies::chicken: return EntityKind::chicken;
    case contracts::AnimalSpecies::cow: return EntityKind::cow;
    case contracts::AnimalSpecies::sheep: return EntityKind::sheep;
    case contracts::AnimalSpecies::pig: return EntityKind::pig;
    }
    return std::nullopt;
}

std::string_view entity_kind_name(EntityKind kind) noexcept;
// The entity type of a kind with its spawn record's payload (a boat's kind).
std::string_view entity_type_name(EntityKind kind, std::uint64_t payload) noexcept;

// Item ages and pickup delays the target versions treat as "never": an item
// of age -32768 never ages, despawns or merges; one with the pickup delay
// 32767 is never picked up and never merges. Items despawn at age 6000.
inline constexpr std::int32_t item_age_never = -32768;
inline constexpr std::uint16_t item_pickup_never = 32767;
inline constexpr std::int32_t item_despawn_age = 6000;
// Items have 5 health (saved as a short); explosions take it away in whole points.
inline constexpr std::int32_t item_health = 5;
// Experience orbs go at age 6000 too, and have 5 health as items do.
inline constexpr std::int32_t orb_despawn_age = 6000;

// Shared by all records, including saved and returning entities.
struct EntityHeader {
    EntityId id;
    entity::Uuid uuid{}; // zero only in worlds without persistent identities
    EntityKind kind{EntityKind::item};
    Vec3 position;
    Vec3 velocity;
    // Ticks the entity has run since it was spawned or loaded; some behavior
    // follows it. A returning entity starts counting again under its new id.
    std::uint32_t tick_count{};
    // Tracked as an int. A release region narrows Air to a short.
    std::int32_t air{damage::max_air};
    Tick last_tick{}; // Logical tick of the last basic advancement; prevents double ticking.
    bool on_ground{};
    // How far it has fallen since it was last on the ground (what landing on
    // farmland reads).
    double fall_distance{};
    // The entity's own random (a java.util.Random state, LevelRandom), which
    // an experience orb's first motion and its jumps in lava, an anvil's wear
    // and the way items and orbs move out of blocks draw from; seeded with
    // the entity's id when first used (`seeded`), as the reference harness
    // seeds it (the official servers seed it from the clock), an item's after
    // the two floats it drew when it was made.
    bool seeded{};
    std::uint64_t own_random{};
    // How far pistons have pushed it in the tick `piston_tick` (at most 0.51
    // on each axis in one tick).
    Tick piston_tick{};
    Vec3 piston_push{};
    // Saved with a chunk that loaded again: the tick it comes back, under a
    // new id (0: it is in the level).
    Tick returns{};
    bool operator==(const EntityHeader&) const = default;
};

// Saved angles belong to the dropped entity, independent of its stack.
// Numeric equality is used by the change feed. Storage preserves both signs of zero.
struct ItemRotation {
    float yaw{}, pitch{};
    bool operator==(const ItemRotation&) const = default;
    [[nodiscard]] bool finite() const { return std::isfinite(yaw) && std::isfinite(pitch); }
    [[nodiscard]] std::uint64_t bits() const {
        return (std::uint64_t{std::bit_cast<std::uint32_t>(yaw)} << 32) | std::bit_cast<std::uint32_t>(pitch);
    }
};

// A contact is accepted for the next eligible entity turn, independently
// of the block then at the source. A Nether contact remembers which
// interior block to measure, including a crossing that ended outside.
struct ItemPortalState {
    bool pending{}, returning{};
    std::int32_t cooldown{};
    std::optional<BlockPos> nether_entry;

    constexpr ItemPortalState() noexcept = default;
    constexpr ItemPortalState(bool enter, std::int32_t ticks = 0, bool leave = false) noexcept
        : pending(enter), returning(leave), cooldown(ticks) {}
    [[nodiscard]] bool waiting() const noexcept { return pending || returning || nether_entry; }
    [[nodiscard]] bool active() const noexcept { return waiting() || cooldown != 0; }
    [[nodiscard]] bool valid() const noexcept {
        if (nether_entry)
            return !pending && !returning && !cooldown && contracts::within_border(*nether_entry) &&
                   nether_entry->y >= -64 && nether_entry->y < 320;
        return !(pending && returning) && (waiting() ? cooldown == 0 : cooldown >= 0);
    }
    [[nodiscard]] bool needs_nether(contracts::DimensionId level) const noexcept {
        return nether_entry || (level == contracts::DimensionId::the_nether && active());
    }
    [[nodiscard]] bool accepts(contracts::DimensionId level) const noexcept {
        if (!active()) return true;
        if (level == contracts::DimensionId::overworld) return !returning;
        if (level == contracts::DimensionId::the_nether)
            return !pending && !returning && (!nether_entry || (nether_entry->y >= 0 && nether_entry->y < 256));
        return level == contracts::DimensionId::the_end && !pending && !nether_entry;
    }
    bool operator==(const ItemPortalState&) const = default;
};

struct ItemPayload {
    ItemStack stack;
    std::int32_t age{}, health{item_health}, fire{};
    std::uint16_t pickup_delay{};
    bool command_summon{}, no_gravity{};
    ItemRotation rotation{};
    ItemPortalState portal{};

    // Use the padding before the angles while keeping the old argument order.
    ItemPayload() = default;
    ItemPayload(ItemStack value, std::int32_t ticks = 0, std::int32_t hp = item_health, std::int32_t burn = 0,
                std::uint16_t delay = 0, ItemRotation angles = {}, bool summoned = false)
        : stack(std::move(value)), age(ticks), health(hp), fire(burn), pickup_delay(delay),
          command_summon(summoned), rotation(angles) {}
    bool operator==(const ItemPayload&) const = default;
};
struct OrbPayload {
    std::int32_t experience{}, orbs{1}, age{}, health{item_health};
    bool launch{}; // waiting for a final id before its first motion, never saved
    bool operator==(const OrbPayload&) const = default;
};
struct FallingPayload {
    BlockState carried{};
    std::uint32_t fall_time{};
    bool operator==(const FallingPayload&) const = default;
};
struct TntPayload {
    std::int32_t fuse{};
    bool operator==(const TntPayload&) const = default;
};
// Only bow arrows carry this state. The owner is a persistent player
// identity, never a connection or the observer's entity number.
struct PlayerArrow {
    contracts::PlayerKey owner;
    bool creative_only{};
    bool critical{};
    std::uint8_t shake{};
    float yaw{}, pitch{};
    bool left_owner{};
    std::uint8_t power{}, punch{};
    // An empty stack is the original ordinary arrow. Store a single
    // recoverable item for other ammunition, including its components.
    contracts::ItemStack projectile{};
    bool operator==(const PlayerArrow&) const = default;
};
struct ArrowPayload {
    bool in_ground{};
    std::int32_t life{}, fire{};
    std::optional<PlayerArrow> shot{};
    bool operator==(const ArrowPayload&) const = default;
};
// A throw uses the persistent shooter identity. Dispensers and earlier
// records carry no throw, so their existing projectile behavior is separate.
struct SnowballThrow {
    contracts::PlayerKey owner;
    float yaw{}, pitch{};
    bool left_owner{};
    contracts::ItemStack projectile{}; // empty for an ordinary snowball
    bool operator==(const SnowballThrow&) const = default;
};
struct SnowballPayload {
    std::optional<SnowballThrow> thrown{};
    bool operator==(const SnowballPayload&) const = default;
};
struct EggPayload {
    // The throw keeps its own launch and hatch stream in EntityHeader.
    // Empty projectile means a plain, unmodified egg.
    std::optional<SnowballThrow> thrown{};
    bool operator==(const EggPayload&) const = default;
};
struct ExperienceBottlePayload {
    // Empty projectile means a single ordinary bottle. The entity's
    // own stream survives flight and supplies the yield at contact.
    std::optional<SnowballThrow> thrown{};
    bool in_water{}; // at the end of the preceding turn
    bool operator==(const ExperienceBottlePayload&) const = default;
};
struct SplashPayload {
    // Always retain one complete potion, including an unmodified bottle.
    std::optional<SnowballThrow> thrown{};
    bool in_water{};
    bool operator==(const SplashPayload&) const = default;
};
struct EnderPearlPayload {
    // The owner is a persistent player key, even after the player
    // changes levels. An empty item denotes an ordinary pearl.
    std::optional<SnowballThrow> thrown{};
    bool in_water{};
    // Turns until renewal in this chunk. Zero requests a new ticket.
    static constexpr std::uint8_t renew_after = 39;
    std::uint8_t ticket_delay{};
    bool operator==(const EnderPearlPayload&) const = default;
};
// Successful player contacts can qualify a later environmental death
// for experience through the 99th completed creature turn.
inline constexpr std::uint8_t player_credit_ticks = 100;

// The active portion of the release servers' signed short Fire field.
inline constexpr std::uint16_t max_creature_fire = 32767;

// A target is a player identity, never a session or runtime entity number.
// A stale target can survive a save and is checked against the live roster.
struct EndermiteActivity {
    contracts::PlayerKey target{};
    float last_hit{};
    std::uint16_t idle_ticks{};
    std::uint8_t attack_delay{}, unseen{}, search_delay{}, waypoint{};
    std::uint16_t arrow_fire{};
    bool operator==(const EndermiteActivity&) const = default;
};
// A pearl-born endermite ages independently of the runtime ID.
struct EndermitePayload {
    static constexpr std::uint16_t expires = 2400;
    float yaw{}, pitch{}, head_yaw{}, health{8.f};
    std::uint16_t lifetime{};
    std::uint8_t hurt_time{}, death_time{};
    std::uint8_t player_credit{};
    EndermiteActivity activity{};
    EndermiteTraits traits{};
    [[nodiscard]] std::int32_t saved_lifetime() const noexcept { return traits.extended_lifetime.value_or(lifetime); }
    void set_lifetime(std::int32_t value) noexcept {
        if (value >= 0 && value < expires) {
            lifetime = static_cast<std::uint16_t>(value);
            traits.extended_lifetime.reset();
        } else {
            lifetime = 0;
            traits.extended_lifetime = value;
        }
    }
    [[nodiscard]] bool valid_traits(const EndermiteTraits& t) const noexcept {
        if (t.extended_lifetime && (lifetime || (*t.extended_lifetime >= 0 && *t.extended_lifetime < expires))) return false;
        if (t.restored_hurt && (t.restored_hurt > 10 || hurt_time || !health)) return false;
        return !t.follow_bonus || std::isfinite(*t.follow_bonus);
    }
    [[nodiscard]] bool active() const noexcept { return activity != EndermiteActivity{}; }
    [[nodiscard]] std::uint16_t extended_fire() const noexcept {
        return activity.arrow_fire > 100 ? activity.arrow_fire : 0;
    }
    bool operator==(const EndermitePayload&) const = default;
};
struct MinecartPayload {
    bool in_water{};
    float yaw{};
    bool flipped{};
    bool operator==(const MinecartPayload&) const = default;
};
struct BoatPayload {
    std::uint8_t variant{}, status{};
    double last_dy{};
    bool operator==(const BoatPayload&) const = default;
};

// A void hit precedes the age and injury clocks. A ground impact
// happens after them and can leave a dying animal at death time zero.
// Keep the source even after the transient timers expire.
struct AnimalInjury {
    std::uint8_t damage{}, hurt_time{}, death_time{};
    bool landed : 1 {};
    // A nonzero loss identifies an arrow wound. Persist the amount
    // separately from cumulative injury during the hurt window.
    std::uint8_t arrow_damage : 6 {};
    // Healing can leave a live hurt window or residual motion even
    // after an arrow loss or a later landing has been healed.
    bool recovered : 1 {};

    [[nodiscard]] constexpr bool healing_required() const noexcept {
        return arrow_damage > damage || (landed && !damage);
    }
    [[nodiscard]] constexpr bool active() const noexcept {
        return damage || hurt_time || death_time || landed || arrow_damage || recovered;
    }
    [[nodiscard]] static constexpr unsigned maximum(EntityKind kind) noexcept {
        switch (kind) {
        case EntityKind::pig:
        case EntityKind::cow: return 10;
        case EntityKind::sheep: return 8;
        case EntityKind::chicken: return 4;
        default: return 0;
        }
    }
    [[nodiscard]] constexpr bool dead(EntityKind kind) const noexcept {
        return damage && damage == maximum(kind);
    }
    [[nodiscard]] constexpr bool valid(EntityKind kind) const noexcept {
        const auto limit = maximum(kind);
        if (arrow_damage && (landed || arrow_damage > limit)) return false;
        if (recovered != healing_required()) return false;
        const bool impact = landed || arrow_damage;
        if (!limit || damage > limit || hurt_time > (impact ? 10 : 9) || death_time > 19) return false;
        if (landed && kind == EntityKind::chicken) return false;
        // A stronger arrow within the same window can finish the
        // animal without resetting its original hurt countdown.
        if (damage == limit && arrow_damage)
            return (death_time || hurt_time) && hurt_time <= (death_time < 10 ? 10 - death_time : 0);
        if (damage == limit)
            return (death_time || impact) && hurt_time == (death_time < 10 ? 10 - death_time : 0);
        return !death_time && (impact || damage % 4 == 0) && (damage || recovered || !hurt_time);
    }
    bool operator==(const AnimalInjury&) const = default;
};

// Independent of the mate UUID, love cause and courtship duration.
// Each active turn resolves a live player again.
struct FoodFollow {
    bool active{};
    std::uint8_t cooldown{};
    std::uint8_t waypoint{};
    [[nodiscard]] constexpr bool present() const noexcept { return active || cooldown || waypoint; }
    bool operator==(const FoodFollow&) const = default;
};

using ChickenVariant = contracts::AnimalVariant;

// Kind gives the species. The entity header owns the random stream.
struct AnimalPayload {
    animal::Timers timers;
    AnimalInjury injury{};
    std::int32_t forced_age{};
    FoodFollow food_follow{};
    // In memory only. The two wire flags remain independent booleans.
    bool no_gravity : 1 {};
    bool sheared : 1 {}; // Adult sheep only.
    // A checked dye index. Keep invalid 16..63 distinguishable in
    // memory and check the full byte before assigning it on input.
    std::uint8_t wool_color : 6 {};
    // A zero-loss impact has its own protection window. When it
    // expires only a fixed body with residual motion needs a record.
    std::optional<std::uint8_t> snow_contact{};
    contracts::AnimalVariant variant{};
    bool hatched{};
    std::uint8_t player_credit{};
    // Anvil preserves the remaining hurt animation, but a reloaded
    // animal immediately accepts a new hit. Native wounds keep their
    // existing protection and never need this extra clock.
    std::uint8_t restored_hurt{};
    // An explicitly stored all-zero UUID is distinct from an absent cause.
    std::optional<contracts::PlayerKey> love_cause{};
    animal::BreedActivity activity{};
    constexpr AnimalPayload() = default;
    constexpr AnimalPayload(animal::Timers counters, bool floating = false, std::int32_t growth = 0,
                            std::optional<contracts::PlayerKey> cause = {}, animal::BreedActivity brain = {},
                            AnimalInjury wound = {}) noexcept
        : timers(counters), injury(wound), forced_age(growth), no_gravity(floating), love_cause(cause), activity(brain) {}
    [[nodiscard]] bool has_feeding_data() const noexcept { return forced_age != 0 || love_cause.has_value(); }
    [[nodiscard]] bool fixed_profile() const noexcept {
        return activity.origin == animal::BreedOrigin::stationary ||
               activity.origin == animal::BreedOrigin::controlled;
    }
    // Marker 92 attaches a single byte to an injury. A healthy
    // target, or a longer timer, needs its own marker instead.
    [[nodiscard]] std::uint16_t extended_fire() const noexcept {
        return timers.arrow_fire > 100 || (!injury.damage && !injury.recovered) ? timers.arrow_fire : 0;
    }
    [[nodiscard]] bool fixed_wound() const noexcept { return fixed_profile() && injury.arrow_damage; }
    [[nodiscard]] bool fixed_motion() const noexcept {
        return fixed_profile() && (injury.arrow_damage || snow_contact);
    }
    // Marker 102 owns all chick data, including the adult state of
    // birds born here. Other chickens, cows and pigs use marker 110.
    [[nodiscard]] bool chicken_offspring(EntityKind kind) const noexcept {
        return kind == EntityKind::chicken &&
               (activity.origin == animal::BreedOrigin::born || activity.origin == animal::BreedOrigin::flock_born);
    }
    [[nodiscard]] bool chicken_data(EntityKind kind) const noexcept {
        return chicken_offspring(kind) && (hatched || variant != contracts::AnimalVariant::temperate);
    }
    [[nodiscard]] bool variant_slot(EntityKind kind) const noexcept {
        return kind == EntityKind::cow || kind == EntityKind::pig ||
               (kind == EntityKind::chicken && !chicken_offspring(kind));
    }
    [[nodiscard]] bool farm_variant(EntityKind kind) const noexcept {
        return variant_slot(kind) && variant != contracts::AnimalVariant::temperate;
    }
    [[nodiscard]] bool valid_variant(EntityKind kind) const noexcept {
        return variant <= contracts::AnimalVariant::cold && (!hatched || chicken_offspring(kind)) &&
               (variant == contracts::AnimalVariant::temperate || kind == EntityKind::chicken ||
                kind == EntityKind::cow || kind == EntityKind::pig);
    }
    [[nodiscard]] bool valid_snow_contact(EntityKind kind, contracts::Vec3 velocity) const noexcept {
        if (!snow_contact) return true;
        if (injury.hurt_time || injury.dead(kind) || *snow_contact > 10) return false;
        return *snow_contact || (fixed_profile() && !fixed_wound() && velocity != contracts::Vec3{});
    }
    bool operator==(const AnimalPayload&) const = default;
};

// Positive zero means the corresponding ordinary injury field is
// sufficient. The remaining health is stored directly: subtracting a
// rounded loss from the maximum can lose small residual health.
struct AnimalFractions {
    float remaining{}, previous{};
    [[nodiscard]] constexpr bool present() const noexcept {
        return std::bit_cast<std::uint32_t>(remaining) || std::bit_cast<std::uint32_t>(previous);
    }
    [[nodiscard]] bool valid(EntityKind, AnimalInjury) const noexcept;
    bool operator==(const AnimalFractions& b) const noexcept {
        return std::bit_cast<std::uint32_t>(remaining) == std::bit_cast<std::uint32_t>(b.remaining) &&
               std::bit_cast<std::uint32_t>(previous) == std::bit_cast<std::uint32_t>(b.previous);
    }
};

// A single player may be both the last attacker and the source of
// experience credit. The two references can expire on different turns
// after an Anvil load. Stamps use the actor's own 32-bit tick counter.
struct AnimalAttacker {
    contracts::PlayerKey owner{};
    std::int32_t player_stamp{}, mob_stamp{};
    // Keep the original timestamp until this actor takes its first
    // turn, so an untouched conversion preserves the original record.
    std::int32_t previous_stamp{};
    bool player{}, mob{}, loading{};
    bool operator==(const AnimalAttacker&) const = default;
    [[nodiscard]] bool present() const noexcept { return *this != AnimalAttacker{}; }
    [[nodiscard]] std::int32_t elapsed(std::uint32_t tick) const noexcept {
        return static_cast<std::int32_t>(tick - static_cast<std::uint32_t>(mob_stamp));
    }
    [[nodiscard]] std::uint32_t player_age(std::uint32_t tick) const noexcept {
        return tick - static_cast<std::uint32_t>(player_stamp);
    }
    [[nodiscard]] std::uint8_t remaining(std::uint32_t tick) const noexcept {
        const auto age = player_age(tick);
        return player && age < player_credit_ticks ? static_cast<std::uint8_t>(player_credit_ticks - age) : 0;
    }
    [[nodiscard]] bool valid(std::uint32_t tick, std::uint8_t credit, bool dead) const noexcept;
};

// The flat checkpoint and digest projection. The versioned body interleaves
// these fields with the header, even for kinds which do not use them.
struct EntityFields {
    // Items: the stack, its age (a merge keeps the younger one's) and the
    // ticks until players may pick it up. Experience orbs: their age too.
    ItemStack stack;
    std::int32_t age{};
    std::uint16_t pickup_delay{};
    std::int32_t health{item_health};
    // Experience orbs: the experience each holds and how many orbs merged
    // into it (it holds `orbs` times `experience`).
    std::int32_t experience{};
    std::int32_t orbs{1};
    // Falling blocks: the block it carries and the ticks it has fallen.
    BlockState carried{};
    std::uint32_t fall_time{};
    // Primed TNT: the ticks until it explodes.
    std::int32_t fuse{};
    // Arrows: whether it is stuck in a block and the ticks it has been, and
    // the ticks it burns for.
    bool in_ground{};
    std::int32_t life{};
    std::int32_t fire{};
    // Boats: the kind of boat (boat_types), the state it was in last tick (1
    // in water, 2 under water, 3 under flowing water, 4 on land, 5 in the
    // air; 0 none yet) and its last vertical move.
    std::uint8_t variant{};
    std::uint8_t status{};
    double last_dy{};
    // Bottles and pearls also use the in_water field for the next drag factor.
    // Minecarts: whether water held it at the end of its last tick (what its
    // next tick's motion follows; none before its first), its yaw in degrees
    // (which decides whether another minecart pushes it) and whether the yaw
    // is turned against its motion.
    bool in_water{};
    float yaw{};
    bool flipped{};
    ItemRotation item_rotation{};
    std::optional<AnimalPayload> animal{};
    bool command_summon{};
    ItemPortalState item_portal{};
    bool item_no_gravity{};
    std::optional<contracts::PlayerKey> item_owner{};
    std::optional<PlayerArrow> player_arrow{};
    std::vector<effects::Effect> animal_effects{};
    // Uninjured livestock and endermites have no arrow-effect slot.
    std::vector<effects::Effect> splash_effects{};
    AnimalFractions animal_fractions{};
    AnimalAttacker animal_attacker{};
    AnimalEffectProfile animal_profile{};
    AnimalTraits animal_traits{};
    AnimalName animal_name{};
    std::optional<SnowballThrow> player_snowball{};
    std::optional<SnowballThrow> player_egg{};
    std::optional<SnowballThrow> player_bottle{};
    std::optional<SnowballThrow> player_splash{};
    std::optional<SnowballThrow> player_pearl{};
    std::uint8_t pearl_ticket_delay{};
    std::optional<EndermitePayload> endermite{};
    bool operator==(const EntityFields&) const = default;
};

struct Entity : EntityHeader {
    Entity() = default;
    explicit Entity(EntityKind k) { set_kind(k); }
    // Seed a stationary animal before publishing its first appearance.
    // Returning entities keep their stored stream across id changes.
    void assign_spawn_id(EntityId assigned) noexcept {
        id = assigned;
        if (animal_species(kind) && !seeded) {
            own_random = animal::birth_random(id);
            seeded = true;
        }
    }
    void set_kind(EntityKind); // start with that kind's defaults, keeping the common header
    ItemPayload& item() { return std::get<ItemPayload>(payload_); }
    const ItemPayload& item() const { return std::get<ItemPayload>(payload_); }
    OrbPayload& orb() { return std::get<OrbPayload>(payload_); }
    const OrbPayload& orb() const { return std::get<OrbPayload>(payload_); }
    FallingPayload& falling() { return std::get<FallingPayload>(payload_); }
    const FallingPayload& falling() const { return std::get<FallingPayload>(payload_); }
    TntPayload& tnt() { return std::get<TntPayload>(payload_); }
    const TntPayload& tnt() const { return std::get<TntPayload>(payload_); }
    ArrowPayload& arrow() { return std::get<ArrowPayload>(payload_); }
    const ArrowPayload& arrow() const { return std::get<ArrowPayload>(payload_); }
    SnowballPayload& snowball() { return std::get<SnowballPayload>(payload_); }
    const SnowballPayload& snowball() const { return std::get<SnowballPayload>(payload_); }
    EggPayload& egg() { return std::get<EggPayload>(payload_); }
    const EggPayload& egg() const { return std::get<EggPayload>(payload_); }
    ExperienceBottlePayload& experience_bottle() { return std::get<ExperienceBottlePayload>(payload_); }
    const ExperienceBottlePayload& experience_bottle() const { return std::get<ExperienceBottlePayload>(payload_); }
    SplashPayload& splash() { return std::get<SplashPayload>(payload_); }
    const SplashPayload& splash() const { return std::get<SplashPayload>(payload_); }
    EnderPearlPayload& ender_pearl() { return std::get<EnderPearlPayload>(payload_); }
    const EnderPearlPayload& ender_pearl() const { return std::get<EnderPearlPayload>(payload_); }
    EndermitePayload& endermite() { return std::get<EndermitePayload>(payload_); }
    const EndermitePayload& endermite() const { return std::get<EndermitePayload>(payload_); }
    MinecartPayload& minecart() { return std::get<MinecartPayload>(payload_); }
    const MinecartPayload& minecart() const { return std::get<MinecartPayload>(payload_); }
    BoatPayload& boat() { return std::get<BoatPayload>(payload_); }
    const BoatPayload& boat() const { return std::get<BoatPayload>(payload_); }
    AnimalPayload& animal();
    const AnimalPayload& animal() const;
    [[nodiscard]] const std::vector<effects::Effect>& animal_effects() const noexcept;
    [[nodiscard]] bool set_animal_effects(std::vector<effects::Effect>);
    [[nodiscard]] bool set_splash_effects(std::vector<effects::Effect>);
    [[nodiscard]] AnimalFractions animal_fractions() const noexcept;
    [[nodiscard]] AnimalAttacker animal_attacker() const noexcept;
    [[nodiscard]] const AnimalName& animal_display() const noexcept;
    [[nodiscard]] const contracts::ComponentPatch& animal_name() const noexcept { return animal_display().text; }
    [[nodiscard]] bool animal_name_visible() const noexcept { return animal_display().visible; }
    [[nodiscard]] bool set_animal_name(contracts::ComponentPatch, bool visible, bool persistent = false);
    [[nodiscard]] bool supports_animal_name(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] EndermiteTraits endermite_traits() const noexcept;
    [[nodiscard]] bool set_endermite_traits(EndermiteTraits);
    [[nodiscard]] AnimalTraits animal_traits() const noexcept;
    [[nodiscard]] bool valid_animal_traits(const AnimalTraits&) const noexcept;
    [[nodiscard]] bool set_animal_traits(AnimalTraits);
    [[nodiscard]] bool supports_animal_traits(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] AnimalEffectProfile animal_effect_profile() const noexcept;
    [[nodiscard]] bool valid_animal_effect_profile(const AnimalEffectProfile&) const noexcept;
    [[nodiscard]] bool set_animal_effect_profile(AnimalEffectProfile);
    [[nodiscard]] bool supports_animal_effect_profile(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool set_animal_attacker(AnimalAttacker);
    [[nodiscard]] bool supports_animal_attacker(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] float animal_health() const noexcept;
    [[nodiscard]] float animal_last_hit() const noexcept;
    [[nodiscard]] bool set_animal_health(float remaining, float previous);
    [[nodiscard]] bool set_animal_extra(AnimalFractions, std::vector<effects::Effect>);
    // A pickup restriction names a persistent recipient, independent of
    // the connection and of the entity that may have thrown this stack.
    [[nodiscard]] std::optional<contracts::PlayerKey> item_owner() const noexcept;
    [[nodiscard]] bool set_item_owner(std::optional<contracts::PlayerKey>);

    std::int32_t& health() { return kind == EntityKind::item ? item().health : orb().health; }
    [[nodiscard]] bool matches_kind() const noexcept { return payload_.index() + 1 == static_cast<unsigned>(kind); }
    // Unversioned consumers, including Anvil export, only handle the original kinds.
    [[nodiscard]] bool has_active_kind(std::string_view rules = {}) const noexcept {
        if (air != damage::max_air && (rules != contracts::portal_rules ||
            (!animal_species(kind) && kind != EntityKind::endermite))) return false;
        if (animal_fractions().present() && rules != contracts::portal_rules) return false;
        if (rules != contracts::portal_rules && animal_attacker().present()) return false;
        if (rules != contracts::portal_rules && animal_display().present()) return false;
        if (rules != contracts::portal_rules && animal_traits().present()) return false;
        if (rules != contracts::portal_rules && animal_effect_profile().present()) return false;
        if (!animal_effects().empty() && rules != contracts::portal_rules) return false;
        if (kind == EntityKind::arrow && matches_kind() && arrow().shot && rules != contracts::portal_rules) return false;
        if (kind == EntityKind::endermite)
            return rules == contracts::portal_rules && seeded && matches_kind();
        if (kind == EntityKind::ender_pearl)
            return rules == contracts::portal_rules && seeded && matches_kind() && ender_pearl().thrown.has_value();
        if (kind == EntityKind::splash)
            return rules == contracts::portal_rules && seeded && matches_kind() && splash().thrown.has_value();
        if (kind == EntityKind::experience_bottle)
            return rules == contracts::portal_rules && seeded && matches_kind() && experience_bottle().thrown.has_value();
        if (kind == EntityKind::egg)
            return rules == contracts::portal_rules && seeded && matches_kind() && egg().thrown.has_value();
        if (kind == EntityKind::snowball && matches_kind() && snowball().thrown && rules != contracts::portal_rules) return false;
        if (matches_kind() && animal_species(kind) && rules != contracts::portal_rules &&
            (animal().player_credit || animal().timers.arrow_fire || animal().restored_hurt))
            return false;
        if (matches_kind() && animal_species(kind) && animal().snow_contact && rules != contracts::portal_rules)
            return false;
        if (matches_kind() && animal_species(kind) && animal().fixed_wound() && rules != contracts::portal_rules)
            return false;
        if (kind == EntityKind::pig && rules != contracts::portal_rules) return false;
        if (kind == EntityKind::sheep && matches_kind() && (animal().sheared || animal().wool_color) &&
            rules != contracts::portal_rules)
            return false;
        if (gravity_free_item() || item_owner()) return rules == contracts::portal_rules;
        return matches_kind() && !has_breeding_activity() && ((kind >= EntityKind::item && kind <= EntityKind::experience_orb) ||
                                  (contracts::has_player_rules(rules) && animal_species(kind)));
    }
    [[nodiscard]] bool has_breeding_activity() const noexcept {
        return animal_species(kind) && matches_kind() && animal().activity != circuit::gameplay::animal::BreedActivity{};
    }
    [[nodiscard]] bool has_cow_activity() const noexcept {
        return kind == EntityKind::cow && has_breeding_activity();
    }
    [[nodiscard]] bool has_item_portal_state() const noexcept {
        return kind == EntityKind::item && matches_kind() && item().portal.active();
    }
    [[nodiscard]] bool gravity_free_item() const noexcept {
        return kind == EntityKind::item && matches_kind() && item().no_gravity;
    }
    [[nodiscard]] bool command_summoned_item() const noexcept {
        return kind == EntityKind::item && matches_kind() && item().command_summon;
    }
    [[nodiscard]] bool supports_endermite(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_pearl(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_splash(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_bottle(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_egg(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_animal_variant(const contracts::VersionBundle& bundle) const noexcept {
        if (!animal_species(kind)) return true;
        if (!matches_kind() || !animal().valid_variant(kind)) return false;
        if (animal().variant == contracts::AnimalVariant::temperate && !animal().hatched) return true;
        return bundle.rules && bundle.rules->id == contracts::portal_rules &&
               (bundle.protocol == 772 || (bundle.protocol == 769 &&
                                           animal().variant == contracts::AnimalVariant::temperate));
    }
    [[nodiscard]] bool supports_item_origin(const contracts::VersionBundle& bundle) const noexcept {
        if (gravity_free_item())
            return (bundle.protocol == 769 || bundle.protocol == 772) &&
                   bundle.rules && bundle.rules->id == contracts::portal_rules;
        return !command_summoned_item() || ((bundle.protocol == 769 || bundle.protocol == 772) &&
                                           bundle.rules && contracts::has_player_rules(bundle.rules->id));
    }
    [[nodiscard]] EntityFields fields() const;
    // Reject foreign payloads before replacing the record. Preserve inactive
    // signed zeros and empty-stack metadata that the legacy rules accepted.
    [[nodiscard]] bool restore_fields(EntityKind, const EntityFields&);
    [[nodiscard]] const ItemStack& saved_stack() const;
    [[nodiscard]] double saved_last_dy() const;
    [[nodiscard]] float saved_yaw() const;
    bool operator==(const Entity&) const;

private:
    // Each stable kind owns its slot, including the four kinds that
    // share a timer schema. Retagging a payload cannot change its species.
    std::variant<ItemPayload, FallingPayload, TntPayload, ArrowPayload, SnowballPayload, MinecartPayload,
                 BoatPayload, OrbPayload, AnimalPayload, AnimalPayload, AnimalPayload, AnimalPayload, EggPayload,
                 ExperienceBottlePayload, EnderPearlPayload, EndermitePayload, SplashPayload> payload_;
    void install_animal_extra(AnimalFractions, std::vector<effects::Effect>, AnimalAttacker, AnimalEffectProfile,
                              AnimalTraits, const AnimalName&);
    void keep_animal_extra(AnimalFractions, std::vector<effects::Effect>);
    struct Extra;
    std::shared_ptr<const Extra> extra_; // retained item data, legacy fields or active effects
};

class RuleContext;
struct EntityDescriptor {
    EntityKind kind;
    std::string_view wire_type; // default for variants, refined by entity_type_name
    std::uint8_t payload_version; // schema of the kind, independent of the checkpoint envelope
    double width, height;
    void (*tick)(RuleContext&, EntityId, Entity&);
    bool (*equal_payload)(const Entity&, const Entity&);
};
[[nodiscard]] const EntityDescriptor* entity_descriptor(EntityKind) noexcept;
[[nodiscard]] std::optional<std::string_view> entity_payload_fault(const Entity& e);
// The boats both target versions have, by BoatPayload::variant.
inline constexpr std::array<std::string_view, 10> boat_types{"minecraft:oak_boat", "minecraft:spruce_boat", "minecraft:birch_boat",
                                                              "minecraft:jungle_boat", "minecraft:acacia_boat", "minecraft:cherry_boat",
                                                              "minecraft:dark_oak_boat", "minecraft:mangrove_boat", "minecraft:pale_oak_boat",
                                                              "minecraft:bamboo_raft"};
// What a spawn or load record says about the entity: an item's stack
// (packed), a falling block's state (raw), primed TNT's fuse, an experience
// orb's experience (low 32 bits) and orbs (high 32 bits).
[[nodiscard]] inline std::uint64_t entity_payload(const Entity& e) {
    switch (e.kind) {
    case EntityKind::falling_block: return e.falling().carried.raw();
    case EntityKind::primed_tnt: return static_cast<std::uint32_t>(e.tnt().fuse);
    case EntityKind::boat: return e.boat().variant;
    case EntityKind::experience_orb:
        return static_cast<std::uint32_t>(e.orb().experience) | static_cast<std::uint64_t>(static_cast<std::uint32_t>(e.orb().orbs)) << 32;
    default: return contracts::pack_stack(e.saved_stack());
    }
}
// A valid item age: -32768 or 0 to 32767, as the target versions save it.
[[nodiscard]] constexpr bool valid_item_age(std::int64_t age) noexcept { return age >= item_age_never && age <= 32767; }

// `unloaded`: saved with its chunk, which may load it again (entity_loaded).
enum class RemovalReason : std::uint8_t {
    despawned = 1, fell_out_of_world = 2, picked_up = 3, command = 4, merged = 5, unloaded = 6, exploded = 7, hurt = 8,
    changed_dimension = 9
};

// A pearl is absent from every level while its owner is offline.
// Player data owns the UUID. A later join supplies a fresh runtime ID
// and starts a new water and chunk ticket history at the saved position.
struct SavedPearl {
    contracts::DimensionId dimension{};
    entity::Uuid uuid{};
    Vec3 position{}, velocity{};
    std::uint64_t own_random{};
    float yaw{}, pitch{};
    bool left_owner{};
    ItemStack projectile{};
    [[nodiscard]] static SavedPearl save(const Entity&, contracts::DimensionId);
    [[nodiscard]] Entity resume(contracts::PlayerKey, EntityId) const;
    bool operator==(const SavedPearl&) const = default;
};

// A player's inventory in the simulation: the slots of the player's own window
// (see contracts::player_slots) and the stack carried by the cursor. Only
// players with an item appear in dumps.
struct PlayerInventory {
    contracts::PlayerKey player;
    std::array<ItemStack, contracts::player_slots> slots{};
    ItemStack cursor;
    // The crafting table window the player has open: its result (0) and
    // grid (1-9, row by row); empty while none is open.
    std::array<ItemStack, contracts::table_slots> table{};
    // The crafting recipe last placed into that grid from the recipe book
    // (an index of the game data's crafting recipes; -1: none): while the
    // grid stays as placed it makes the result, before an earlier recipe that
    // takes the same grid (both official servers; client/ns_place).
    std::int32_t table_recipe{-1};
    // The stonecutter window the player has open: its input (0) and result
    // (1), and the recipe chosen among the input's (-1: none).
    std::array<ItemStack, contracts::cutter_slots> cutter{};
    std::int16_t cutter_recipe{-1};
    // The smithing table window the player has open: its template, base,
    // addition and result.
    std::array<ItemStack, contracts::smith_slots> smith{};
    // The grindstone window the player has open: its two inputs and result.
    std::array<ItemStack, contracts::grind_slots> grind{};
    // The loom window the player has open: its banner, dye, pattern item and
    // result, and the pattern chosen among the selectable ones (-1: none).
    std::array<ItemStack, contracts::loom_slots> loom{};
    std::int16_t loom_pattern{-1};
    // The anvil window the player has open: its two inputs and result, the
    // name the player typed (kept for the next item, as the official servers
    // keep it) and the result's level cost.
    std::array<ItemStack, contracts::anvil_slots> anvil{};
    std::string anvil_name;
    std::int32_t anvil_cost{};
    // The enchanting table window the player has open: its item and lapis,
    // and its three offers: their level costs (0: none), and the enchantment
    // each shows and its level (-1: none).
    std::array<ItemStack, contracts::enchant_slots> enchant{};
    std::array<std::int32_t, 3> enchant_costs{};
    std::array<std::int32_t, 3> enchant_clues{-1, -1, -1};
    std::array<std::int32_t, 3> enchant_clue_levels{-1, -1, -1};
    // The player's enchantment seed once enchanting changed it; 0 before
    // (experience::enchantment_seed).
    std::int32_t xp_seed{};
    // The container block whose window the player has open, when it counts
    // its viewers (a chest, a barrel, an ender chest).
    std::optional<BlockPos> viewing{};
    // The player's ender inventory: their own, whichever ender chest they
    // open; kept when they die.
    std::array<ItemStack, contracts::ender_slots> ender{};
    // The cartography table window the player has open: its map, the item
    // beside it and the result.
    std::array<ItemStack, contracts::cartography_slots> cartography{};
    // The beacon window the player has open: its payment.
    std::array<ItemStack, contracts::beacon_slots> beacon{};
    // The crafting recipes the player knows, as the server's recipe book
    // tells them (KnowRecipes): indices of the game data's crafting recipes,
    // ascending. With doLimitedCrafting on, the grids make only these.
    std::vector<std::uint32_t> known_crafting;
    // A drag across slots in progress (several clicks): its stage (0 none,
    // 1 collecting slots), its type (0 split evenly, 1 one each, 2 full
    // stacks) and the slots collected so far, in window numbering.
    std::uint8_t drag_stage{};
    std::uint8_t drag_type{};
    std::vector<std::int16_t> drag_slots;
    // Experience (gameplay/experience.hpp): the player's level, the progress
    // toward the next one (in single precision, as the target versions keep
    // it), the points gained in all, and the first tick at which the player
    // may take another orb.
    std::int32_t xp_level{};
    float xp_progress{};
    std::int32_t xp_total{};
    Tick xp_ready{};
    // Persistent player rules retain an avatar even with no items or
    // connection. Its PlayerKey is the durable player UUID.
    std::optional<PlayerAvatar> avatar{};
    std::vector<SavedPearl> pearls; // in original flight order
    [[nodiscard]] bool empty() const noexcept {
        const auto none = [](const ItemStack& s) { return s.empty(); };
        return !avatar && pearls.empty() && cursor.empty() && drag_stage == 0 && std::ranges::all_of(slots, none) && std::ranges::all_of(table, none) && table_recipe == -1
            && std::ranges::all_of(cutter, none) && cutter_recipe == -1 && std::ranges::all_of(smith, none)
            && std::ranges::all_of(grind, none) && std::ranges::all_of(loom, none) && loom_pattern == -1
            && std::ranges::all_of(anvil, none) && anvil_name.empty() && anvil_cost == 0 && std::ranges::all_of(enchant, none)
            && enchant_costs == std::array<std::int32_t, 3>{} && enchant_clues == std::array<std::int32_t, 3>{-1, -1, -1}
            && enchant_clue_levels == std::array<std::int32_t, 3>{-1, -1, -1} && xp_seed == 0 && !viewing && std::ranges::all_of(ender, none) && std::ranges::all_of(cartography, none) && std::ranges::all_of(beacon, none) && known_crafting.empty() && xp_level == 0
            && xp_progress == 0.0f && xp_total == 0 && xp_ready == 0;
    }
    bool operator==(const PlayerInventory&) const = default;
};

namespace piston_event {
inline constexpr std::uint8_t extend = 0;
inline constexpr std::uint8_t retract = 1;
} // namespace piston_event

struct BlockEvent {
    BlockPos pos;
    BlockType block{};
    std::uint8_t event{};
    std::uint8_t param{};
    auto operator<=>(const BlockEvent&) const = default;
};

// The fluid registry has separate identities for source and flowing
// variants. Keep these keys disjoint from the block registry. An
// imported tick must survive replacement of the cell before it fires.
namespace fluid_ticks {
inline constexpr std::uint32_t water = 0x40000001;
inline constexpr std::uint32_t flowing_water = 0x40000002;
inline constexpr std::uint32_t lava = 0x40000003;
inline constexpr std::uint32_t flowing_lava = 0x40000004;
[[nodiscard]] constexpr bool is_water(std::uint32_t id) { return id == water || id == flowing_water; }
[[nodiscard]] constexpr bool is_lava(std::uint32_t id) { return id == lava || id == flowing_lava; }
[[nodiscard]] std::uint32_t target(BlockState state);
} // namespace fluid_ticks

struct ScheduledTick {
    BlockPos pos;
    BlockType block{};
    Tick due{};
    std::int8_t priority{};
    // A default registry state for a block, or a fluid_ticks key for a
    // fluid. Zero preserves the historical block-only identity.
    std::uint32_t registry_target{};
    std::uint64_t suborder{}; // Level-wide counter value assigned in serial order.

    constexpr ScheduledTick() = default;
    constexpr ScheduledTick(BlockPos p, BlockType kind = {}, Tick when = {}, std::int8_t rank = {},
                            std::uint64_t serial = {}, std::uint32_t target = {}) noexcept
        : pos(p), block(kind), due(when), priority(rank), registry_target(target), suborder(serial) {}
    bool operator==(const ScheduledTick&) const = default;
};

// A registry tick names a block independently of its properties. The
// scheduler captures the identity at admission, never on restore.
[[nodiscard]] std::uint32_t registry_tick_target(BlockState state) noexcept;
[[nodiscard]] bool matches_tick_target(const ScheduledTick& tick, BlockState state) noexcept;
[[nodiscard]] bool valid_tick_target(const contracts::VersionBundle& bundle, TickList list, const ScheduledTick& tick);

// Redstone torch turn-offs of one column, kept for their burnout (see
// RuleContext::torch_turn_offs): where and when.
using TurnOffs = std::vector<std::pair<BlockPos, Tick>>;
// Forgets the turn-offs before `since`, records one at `pos` at `now` with
// `add`, and returns how many `pos` has.
std::size_t count_turn_offs(TurnOffs& column, BlockPos pos, Tick since, bool add, Tick now);

// Drain order of one tick list.
constexpr bool tick_before(const ScheduledTick& a, const ScheduledTick& b) noexcept {
    if (a.due != b.due) return a.due < b.due;
    if (a.priority != b.priority) return a.priority < b.priority;
    return a.suborder < b.suborder;
}

// A loaded chunk's status, from its load level (contracts::AddTicket).
enum class ChunkLevel : std::uint8_t { unloaded = 0, border = 1, block_ticking = 2, entity_ticking = 3 };
constexpr ChunkLevel status_of(std::uint8_t load_level) noexcept {
    return load_level <= 31 ? ChunkLevel::entity_ticking
         : load_level == 32 ? ChunkLevel::block_ticking
         : load_level == 33 ? ChunkLevel::border
                            : ChunkLevel::unloaded;
}
// What a chunk's simulation level runs.
constexpr bool block_ticking(std::uint8_t simulation_level) noexcept { return simulation_level <= 32; }
constexpr bool entity_ticking(std::uint8_t simulation_level) noexcept { return simulation_level <= 31; }

struct Ticket {
    std::uint32_t id{};
    ChunkPos center;
    std::uint8_t radius{};
    contracts::TicketType type{};
    std::uint8_t level{31};
    Tick expires{};                     // removed at this tick's command phase; 0: never
    contracts::DimensionId dimension{}; // the level whose chunks it loads
    // A player's loading ticket loads without simulating; their simulation
    // ticket simulates without loading.
    [[nodiscard]] constexpr bool loads() const noexcept { return type != contracts::TicketType::player_simulation; }
    [[nodiscard]] constexpr bool simulates() const noexcept { return type != contracts::TicketType::player_loading; }
    // Chunks within this distance of the center take a level of 33 or lower.
    [[nodiscard]] constexpr std::int32_t reach() const noexcept {
        return std::int32_t{radius} + std::max(0, 33 - std::int32_t{level});
    }
    bool operator==(const Ticket&) const = default;
};

// A loaded chunk's levels: its load level and its simulation level (34 and
// higher: none). The simulation level is never below the load level: a chunk
// runs only what both allow.
struct ChunkLevels {
    std::uint8_t load{contracts::unloaded_level};
    std::uint8_t simulation{contracts::unloaded_level};
    bool operator==(const ChunkLevels&) const = default;
};

// Ticket bookkeeping and the level rule. Owned by one executor; changes are
// applied to the active chunk set only at the command-phase boundary.
// Ticket ids are unique over all levels; a ticket loads chunks of its level.
class TicketSet {
public:
    // `now`: the tick whose command phase adds it (for its lifetime).
    contracts::Result<void> add(const contracts::AddTicket& command, contracts::DimensionId dimension, Tick now,
                                const contracts::RuleLimits& limits);
    contracts::Result<void> remove(std::uint32_t id);
    // A player pearl keeps its center active for the next 40 ticks.
    // Further pearls in that chunk can extend the same ticket.
    [[nodiscard]] bool hold_pearl(ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
    // Removes the level's tickets whose lifetime is over by `now`; returns their ids.
    std::vector<std::uint32_t> expire(Tick now, contracts::DimensionId dimension);
    // Restores a ticket as listed.
    contracts::Result<void> restore(const Ticket& ticket, const contracts::RuleLimits& limits);
    // The levels of every chunk some ticket loads (load level 33 or lower),
    // in every level or in one.
    [[nodiscard]] std::map<contracts::ChunkKey, ChunkLevels> levels(std::optional<contracts::DimensionId> only = std::nullopt) const;
    // Whether a forced ticket keeps the level from idling.
    [[nodiscard]] bool keeps_active(contracts::DimensionId dimension) const;
    [[nodiscard]] std::vector<Ticket> list() const;

private:
    std::map<std::uint32_t, Ticket> tickets_;
};

// A player in a level (contracts::PlayerPresence).
struct Presence {
    contracts::PlayerKey player;
    Vec3 position;
    bool spectator{};
    std::uint8_t held{}; // the hotbar slot (0-8) in the main hand
    bool operator==(const Presence&) const = default;
};

// Whether a level ticks its entities and block entities at tick `now`: it has
// players or forced chunks, or had them (or started) at most
// contracts::idle_level_ticks ticks ago.
constexpr bool level_awake(bool active, Tick now, Tick last_active, Tick started) noexcept {
    return active || now - std::max(last_active, started) <= contracts::idle_level_ticks;
}

// Whether a non-spectator player is less than 128 blocks horizontally from
// the chunk's center (x * 16 + 8, z * 16 + 8).
template <class Presences>
bool player_near(const Presences& presences, ChunkPos chunk) {
    constexpr double range = 128.0;
    const double cx = static_cast<double>(chunk.x) * 16.0 + 8.0;
    const double cz = static_cast<double>(chunk.z) * 16.0 + 8.0;
    for (const auto& entry : presences) {
        const Presence& p = [&]() -> const Presence& {
            if constexpr (requires { entry.second; }) return entry.second;
            else return entry;
        }();
        if (p.spectator) continue;
        const auto dx = p.position.x - cx, dz = p.position.z - cz;
        if (dx <= -range || dx >= range || dz <= -range || dz >= range) continue;
        if (dx * dx + dz * dz < range * range) return true;
    }
    return false;
}

// The non-spectator player nearest to a position, within `range` of it (the
// first by key of those as near).
template <class Presences>
std::optional<Presence> nearest_player(const Presences& presences, Vec3 at, double range) {
    std::optional<Presence> best;
    double best_distance = range * range;
    for (const auto& entry : presences) {
        const Presence& p = [&]() -> const Presence& {
            if constexpr (requires { entry.second; }) return entry.second;
            else return entry;
        }();
        if (p.spectator) continue;
        const double dx = p.position.x - at.x, dy = p.position.y - at.y, dz = p.position.z - at.z;
        const double d = dx * dx + dy * dy + dz * dz;
        if (d > best_distance || (best && d == best_distance)) continue;
        best = p;
        best_distance = d;
    }
    return best;
}

// Game rules (contracts::SetGameRule). A value is valid for a rule the
// version has outside its experiments: a boolean is 0 or 1, and
// spawnChunkRadius lies in 0-32 (both official servers refuse other values;
// the other integer rules take any value).
contracts::Result<void> check_game_rule(const contracts::VersionBundle& bundle, const contracts::SetGameRule& rule);
// The values an integer rule takes.
struct GameRuleRange {
    std::int32_t min{INT32_MIN}, max{INT32_MAX};
};
GameRuleRange game_rule_range(std::string_view name) noexcept;
// Applies a valid rule to the rules away from their defaults.
void set_game_rule(const contracts::VersionBundle& bundle, std::map<std::string, std::int32_t>& set, const contracts::SetGameRule& rule);
// A rule's value: as set, else the version's default (0 for a rule it lacks).
std::int32_t game_rule_value(const contracts::VersionBundle& bundle, const std::map<std::string, std::int32_t>& set,
                             std::string_view name);

// A dropped chunk's pending ticks keep their remaining delay from
// `saved_at`: the actual unload tick in live worlds, one tick later in
// historical replay. When the chunk is reloaded at `now`, a
// tick due at `due` is due at now + (due - saved_at), overdue ones at once.
// Its scheduled ticks and block entities run again from now + reload_resume;
// its block events at once. Its entities left the level when it dropped
// (removed as unloaded) and come back in the chunk stage of now +
// entity_return, under new ids, with their tick counts starting again; they
// tick from now + reload_resume too.
inline constexpr Tick reload_resume = 2;
inline constexpr Tick entity_return = 1;
constexpr Tick reload_shift(Tick due, Tick saved_at, Tick now) noexcept {
    if (due >= saved_at) return now + (due - saved_at);
    return now - std::min(now, saved_at - due);
}

// Whether a chunk's random ticks run (RuleSet::random_ticks).
template <class Presences>
bool random_ticks_run(contracts::RandomTickRange range, std::uint8_t simulation_level, ChunkPos chunk, const Presences& presences) {
    if (range == contracts::RandomTickRange::entity_ticking) return entity_ticking(simulation_level);
    return block_ticking(simulation_level) && player_near(presences, chunk);
}

// One level's state in a WorldDump. Positions are the level's. The scheduled
// tick sub-order and the block-entity order are per-level counters, as in the
// target versions; entity ids are counted over all levels.
struct LevelDump {
    contracts::DimensionId dimension{};
    std::uint64_t next_suborder{};
    std::uint64_t next_block_entity_order{};
    struct Chunk {
        ChunkPos pos;
        std::uint32_t generation{};
        ChunkLevel level{};                // from the load level
        std::uint8_t load{contracts::unloaded_level};
        std::uint8_t simulation{contracts::unloaded_level};
        // Saved: the tick from which its pending ticks wait (reload_shift).
        // Loaded: the tick its scheduled ticks and block entities run again
        // after a reload, while still ahead; else 0.
        Tick saved_at{};
        Tick resumes{};
        ColumnBiomes biomes{};
        // Nonnegative Anvil InhabitedTime, independent of the save clock.
        std::int64_t inhabited_time{};
        bool operator==(const Chunk&) const = default;
    };
    struct PendingTick {
        TickList list{};
        ScheduledTick tick;
        bool operator==(const PendingTick&) const = default;
    };
    std::vector<Chunk> chunks;                                  // ascending position
    std::vector<std::pair<BlockPos, std::uint32_t>> blocks;     // non-air, ascending position
    std::vector<std::pair<BlockPos, BlockEntity>> block_entities; // ascending position
    std::vector<Entity> entities;                               // ascending id
    std::vector<PendingTick> ticks;                             // by list, then drain order
    std::vector<BlockEvent> block_events;                       // queue order
    TurnOffs turn_offs;                                         // ascending position, then tick
    std::vector<Presence> presences;                            // ascending player
    // The last tick the level had players or forced chunks (contracts::idle_level_ticks).
    Tick last_active{};
    // The state of the level's random sequence (LevelRandom::state).
    std::uint64_t random{};
    // The state random ticks pick positions from (RuleContext::random_tick_pick).
    std::uint32_t random_tick{};
    // The random sequences of loot tables used so far, by id (ascending).
    // The official servers keep one set for the world; Circuit keeps one per
    // level, the same while only the overworld is reached.
    std::vector<std::pair<std::string, RandomSequence>> sequences;
    bool operator==(const LevelDump&) const = default;
    [[nodiscard]] bool pending_hoppers_have_blocks() const;
    // Detached columns have no level-wide block entity counter. During
    // streaming saves, the caller checks the hosts in borrowed sections.
    [[nodiscard]] bool valid_spawners(bool detached, bool borrowed) const;
};

// Canonical, storage-independent view of all simulation state, used to compare
// executors. Unloaded chunk contents are included: unloading must not lose them.
struct WorldDump {
    using Chunk = LevelDump::Chunk;
    using PendingTick = LevelDump::PendingTick;
    Tick time{};
    std::uint64_t next_entity_id{};
    std::optional<entity::Uuid> entity_namespace{}; // persists even when the last entity is gone
    Tick started{}; // the last LevelsStarted command's tick, less one: levels count as active then
    // Game rules away from the bundle's defaults (contracts::SetGameRule).
    std::map<std::string, std::int32_t> game_rules;
    // The day time (contracts::SetDayTime): the world's, as only the
    // overworld has a daylight cycle. It advances by one each tick after the
    // commands while doDaylightCycle is on.
    std::int64_t day_time{};
    // The world's difficulty (contracts::SetDifficulty), peaceful until set.
    std::uint8_t difficulty{};
    // The world's weather (contracts::SetWeather), as the overworld's: only it has weather.
    Weather weather;
    // How new random sequences start (random_sequence.hpp).
    SequenceSettings sequence_settings;
    std::vector<LevelDump> levels;        // ascending dimension; listed with a column, a presence or an active tick
    std::vector<Ticket> tickets;          // ascending id
    std::vector<PlayerInventory> players; // ascending player, non-empty only
    // The maps players made, and the last id given (-1 before the first): a
    // new map takes the next (idcounts.dat's "map").
    std::int32_t last_map_id{-1};
    std::vector<MapData> maps; // ascending id
    ScoreSnapshot scores{}; // Global, independent of column residency.
    BossSnapshot bossbars{};
    StorageSnapshot command_storage{};
    // Unset in histories that have never selected a default. Personal modes
    // stay with the player and are not derived from this field on restore.
    std::optional<std::uint8_t> default_game_mode{};
    bool operator==(const WorldDump&) const = default;
    // Also detect incomplete snapshots at boundaries that cannot keep UUIDs.
    [[nodiscard]] bool has_entity_identity() const;
    [[nodiscard]] bool has_saved_pearls() const;
    [[nodiscard]] bool valid_saved_pearls(const contracts::VersionBundle&) const;
    // A level's state; an empty one when the level has no column.
    [[nodiscard]] const LevelDump& level(contracts::DimensionId dimension) const;
    // The level's entry, added in order when absent.
    LevelDump& level(contracts::DimensionId dimension);
    [[nodiscard]] const LevelDump& overworld() const { return level(contracts::DimensionId::overworld); }
};
// Sorts the order-insensitive sections into canonical order.
void canonicalize(WorldDump& dump);
// Human-readable description of the first difference; empty when equal.
std::string first_difference(const WorldDump& a, const WorldDump& b);
// Order-sensitive 64-bit digest of a canonical dump, for compact reporting.
// Equal digests are not proof of equal states; compare dumps for evidence.
std::uint64_t digest(const WorldDump& dump);

} // namespace circuit::gameplay
