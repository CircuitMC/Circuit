// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/projectile.hpp>
#include <circuit/contracts/saved_attributes.hpp>
#include <circuit/contracts/cat.hpp>
#include <circuit/gameplay/village.hpp>
#include <circuit/gameplay/raid_state.hpp>
#include <circuit/gameplay/equipped_actor.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <string_view>
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/cart_device.hpp>
#include <circuit/contracts/statistics.hpp>
#include <circuit/contracts/fish.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/structures.hpp>
#include <circuit/gameplay/player_profile.hpp>
#include <circuit/gameplay/animal_effect_profile.hpp>
#include <circuit/gameplay/animal_name.hpp>
#include <circuit/gameplay/animal_traits.hpp>
#include <circuit/gameplay/endermite_traits.hpp>
#include <circuit/gameplay/bossbar.hpp>
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/gameplay/sign.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <circuit/gameplay/catalyst.hpp>
#include <circuit/gameplay/conduit.hpp>
#include <circuit/contracts/trial.hpp>
#include <circuit/contracts/excavation.hpp>
#include <circuit/contracts/apiary.hpp>
#include <circuit/contracts/heart.hpp>
#include <circuit/gameplay/end_gateway.hpp>
#include <circuit/gameplay/command_cell.hpp>
#include <circuit/gameplay/warden_state.hpp>
#include <circuit/gameplay/cow_activity.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/entity_tags.hpp>
#include <circuit/gameplay/function_schedule.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/gameplay/weather.hpp>
#include <circuit/gameplay/end_fight.hpp>
#include <circuit/gameplay/ender_dragon.hpp>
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

[[nodiscard]] bool brushable(BlockState state) noexcept;
// Whether a click may do something to this block itself, whatever the player
// holds, so that a brush in hand is not started (clicking_hand).
[[nodiscard]] bool answers_click(BlockState state);
[[nodiscard]] bool hive_block(BlockState state) noexcept;
[[nodiscard]] bool heart_block(BlockState state) noexcept;
[[nodiscard]] bool is_passive_spawner(BlockState state) noexcept;

// A sealed inventory retains the table and the exact signed Anvil seed
// until the first operation that reads the contents. Table 0 has no seed.
struct DeferredLoot {
    enum class Table : std::uint8_t { none, spawn_bonus_chest, named };
    static constexpr std::string_view bonus_name = "minecraft:chests/spawn_bonus_chest";
    Table table{};
    std::int64_t seed{};

    std::string key{};
    [[nodiscard]] std::string_view id() const noexcept {
        return table == Table::spawn_bonus_chest ? bonus_name : std::string_view(key);
    }
    [[nodiscard]] explicit operator bool() const noexcept { return table != Table::none; }
    bool operator==(const DeferredLoot&) const = default;
};

// Both arrays are signed. A completed slot can keep its old times
// until the next insertion, even when there is no item left.
struct CampfireTimes {
    std::array<std::int32_t, 4> progress{};
    std::array<std::int32_t, 4> total{};
    bool operator==(const CampfireTimes&) const = default;
};

struct BlockEntity {
    BlockType kind{};
    std::uint64_t order{}; // Creation order; also the block-entity tick order.
    std::vector<ItemStack> slots;
    std::int16_t cooldown{}; // 0..255, or -1 before the first hopper tick under player rules.
    Tick ticked{};          // Hopper: the last tick it ticked (whether it already ticked this tick).
    std::int32_t signal{}; // Comparator outputs can carry a full command success count.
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
    // As large as a chunk that the import accepts.
    static constexpr std::size_t max_saved_bytes = std::size_t{64} << 20;
    // An active spawner has structured state only. Never interpret an
    // opaque block entity from a previous history as this profile.
    std::optional<contracts::PassiveSpawner> spawner{};
    // The candidates of a spawner with more than one plain creature.
    contracts::cage_plan::Record plan{};
    [[nodiscard]] bool valid_spawner() const;
    // Jukeboxes use one slot. An engaged clock distinguishes the
    // structured form from retained data on a legacy registry block.
    // -1 means stopped, including the period before the first insertion.
    std::optional<std::int64_t> jukebox_ticks{};
    [[nodiscard]] bool playing() const noexcept { return jukebox_ticks && *jukebox_ticks >= 0; }
    [[nodiscard]] bool valid_jukebox() const;
    DeferredLoot loot{};
    [[nodiscard]] bool valid_loot() const;
    // Back, left, right and front. A structured pot always has one slot,
    // including the all-brick form that omits sherds from saved NBT.
    std::optional<std::array<std::uint16_t, 4>> pot_sherds{};
    [[nodiscard]] bool valid_pot() const;
    std::optional<CampfireTimes> campfire{};
    [[nodiscard]] bool valid_campfire() const;
    SignRecord sign{};
    [[nodiscard]] bool valid_sign() const;
    catalyst::Record catalyst{};
    [[nodiscard]] bool valid_catalyst() const;
    std::optional<gateway::State> gateway{};
    [[nodiscard]] bool valid_gateway() const;
    command_cell::Record program{};
    [[nodiscard]] bool valid_program() const;
    vibration::ShriekerRecord shrieker{};
    [[nodiscard]] bool valid_shrieker() const;
    vibration::SensorRecord sensor{};
    [[nodiscard]] bool valid_sensor() const;
    conduit::Record conduit{};
    [[nodiscard]] bool valid_conduit() const;
    contracts::trial::Record trial{};
    [[nodiscard]] bool valid_trial() const;
    contracts::HeartRecord heart{};
    [[nodiscard]] bool valid_heart() const;
    contracts::apiary::Record hive{};
    [[nodiscard]] bool valid_hive() const;
    contracts::Brushable treasure{};
    [[nodiscard]] bool valid_treasure() const;
    // Structure blocks and jigsaw blocks.
    contracts::editor::Record editor{};
    [[nodiscard]] bool valid_editor() const;
    [[nodiscard]] bool bound_inventory() const noexcept { return editor || heart || hive || treasure || trial || conduit || jukebox_ticks || pot_sherds || campfire || sign || sensor || shrieker || catalyst || gateway || program; }
    // Whether the state of a block can hold this bound inventory or loot.
    [[nodiscard]] bool bound_to(BlockState state) const;
    [[nodiscard]] bool bound_protocol(std::int32_t protocol) const {
        if (spawner && !spawner->fits(protocol)) return false;
        if (plan && !plan->fits(protocol)) return false;
        if (heart && !heart->valid()) return false;
        if (hive && (!hive->valid() || !std::ranges::all_of(hive->bees, [&](const auto& bee) {
                return bee.name.empty() || bee.name.protocol() == protocol;
            }))) return false;
        if (treasure && !treasure->valid(protocol)) return false;
        if (trial && !trial.valid(protocol)) return false;
        if (program && !command_cell::valid_memory(*program, protocol)) return false;
        if (!components.empty() && components.protocol() != protocol) return false;
        for (const auto& s : slots)
            if (!s.components.empty() && s.components.protocol() != protocol) return false;
        return true;
    }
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
    endermite = 16, splash = 17, zombie = 18, firework_rocket = 19, drowned = 20, trident = 21,
    skeleton = 22, stray = 23, bogged = 24, lightning_bolt = 25, zombified_piglin = 26,
    cod = 27, salmon = 28, tropical_fish = 29, pufferfish = 30, creeper = 31, area_effect_cloud = 32,
    fishing_bobber = 33, spider = 34, cave_spider = 35, silverfish = 36, iron_golem = 37,
    slime = 38, magma_cube = 39, husk = 40, wither_skeleton = 41, enderman = 42, end_crystal = 43, warden = 44, ender_dragon = 45,
    dragon_fireball = 46, small_fireball = 47, fireball = 48,
    blaze = 49, ghast = 50,
    witch = 51,
    cat = 52, villager = 53, zombie_villager = 54,
    ominous_item_spawner = 55,
    breeze = 56,
    wind_charge = 57, breeze_wind_charge = 58,
    horse = 59, armor_stand = 60, camel = 61, allay = 62,
    hoglin = 63, piglin = 64, piglin_brute = 65, zoglin = 66, strider = 67,
    donkey = 68, mule = 69, skeleton_horse = 70, zombie_horse = 71, llama = 72, trader_llama = 73, llama_spit = 74, happy_ghast = 75,
    pillager = 76, vindicator = 77, evoker = 78, ravager = 79, vex = 80, illusioner = 81,
    evoker_fangs = 82,
    wither = 83, snow_golem = 84, shulker = 85, guardian = 86, elder_guardian = 87, phantom = 88,
    wither_skull = 89, shulker_bullet = 90,
    bat = 91, parrot = 92, wolf = 93, ocelot = 94,
    turtle = 95, squid = 96, glow_squid = 97, dolphin = 98,
    axolotl = 99, frog = 100, tadpole = 101, bee = 102,
    armadillo = 103, goat = 104, panda = 105, fox = 106,
    rabbit = 107, polar_bear = 108, mooshroom = 109, sniffer = 110,
    wandering_trader = 111,
    item_frame = 112, glow_item_frame = 113, painting = 114,
    interaction = 115, marker = 116, item_display = 117, block_display = 118, text_display = 119,
    giant = 120, creaking = 121, eye_of_ender = 122,
};
inline constexpr std::uint8_t entity_kind_count = 123;

[[nodiscard]] inline constexpr bool exhibit_kind(EntityKind kind) noexcept {
    return kind >= EntityKind::interaction && kind <= EntityKind::text_display;
}

[[nodiscard]] inline constexpr contracts::ExhibitType exhibit_type(EntityKind kind) noexcept {
    return static_cast<contracts::ExhibitType>(std::to_underlying(kind) - std::to_underlying(EntityKind::interaction));
}

[[nodiscard]] inline constexpr bool hanging_kind(EntityKind kind) noexcept {
    return kind == EntityKind::item_frame || kind == EntityKind::glow_item_frame || kind == EntityKind::painting;
}

[[nodiscard]] constexpr bool raid_actor(EntityKind kind) noexcept {
    return kind >= EntityKind::pillager && kind <= EntityKind::illusioner;
}

[[nodiscard]] constexpr bool raider(EntityKind kind) noexcept {
    return raid_actor(kind) && kind != EntityKind::vex;
}

[[nodiscard]] constexpr bool wild_kind(EntityKind kind) noexcept {
    return kind >= EntityKind::bat && kind <= EntityKind::wandering_trader;
}

[[nodiscard]] constexpr bool equipped_kind(EntityKind kind) noexcept {
    return (kind >= EntityKind::horse && kind <= EntityKind::trader_llama) || kind == EntityKind::happy_ghast ||
           kind == EntityKind::giant || kind == EntityKind::creaking ||
           wild_kind(kind) || raid_actor(kind) || (kind >= EntityKind::wither && kind <= EntityKind::phantom);
}

// Kinds whose bow or crossbow has a pause that outlives a tick.
[[nodiscard]] constexpr bool rests_between_shots(EntityKind kind) noexcept {
    return kind == EntityKind::piglin || kind == EntityKind::pillager || kind == EntityKind::illusioner;
}

[[nodiscard]] constexpr bool llama_kind(EntityKind k) noexcept {
    return k == EntityKind::llama || k == EntityKind::trader_llama;
}
[[nodiscard]] constexpr bool pack_kind(EntityKind k) noexcept {
    return k == EntityKind::donkey || k == EntityKind::mule || llama_kind(k);
}
[[nodiscard]] constexpr bool undead_horse(EntityKind k) noexcept {
    return k == EntityKind::skeleton_horse || k == EntityKind::zombie_horse;
}
[[nodiscard]] constexpr bool equine(EntityKind k) noexcept {
    return k == EntityKind::horse || pack_kind(k) || undead_horse(k);
}

[[nodiscard]] constexpr bool peaceful_equipped(EntityKind kind) noexcept {
    if (kind >= EntityKind::wither) return kind == EntityKind::snow_golem || wild_kind(kind);
    return equipped_kind(kind) && !raid_actor(kind) && (kind < EntityKind::hoglin || kind >= EntityKind::strider);
}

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

// A block can constrain the next displacement even when it has
// already been removed. Reloading a release region clears this state.
// The portal a body touched last. It leaves by that one, whatever block has
// taken its place since. `unrecorded` is that of an older checkpoint.
enum class PortalContactKind : std::uint8_t { unrecorded, nether, end, gateway };
enum class CreatureDrag : std::uint8_t { none, sweet_berry_bush, powder_snow, cobweb };

struct CreatureContact {
    CreatureDrag drag{};
    bool frost_modifier{};
    bool operator==(const CreatureContact&) const = default;
    [[nodiscard]] bool present() const noexcept { return drag != CreatureDrag::none || frost_modifier; }
    [[nodiscard]] bool valid(std::int32_t frozen_ticks) const noexcept {
        return drag <= CreatureDrag::cobweb && (!frost_modifier || frozen_ticks > 0);
    }
};

// A section lists its entities in the order in which they came into it, and a
// column that loads again brings them back in that order. An entity that has
// not changed its section since it joined the level is placed by its id.
struct SectionPlace {
    std::uint64_t last{}; // the last entity id given before it changed the section
    Tick tick{};          // when it did; 0: never
    std::uint32_t turn{}; // among the changes of that tick
    bool operator==(const SectionPlace&) const = default;
    [[nodiscard]] bool moved() const noexcept { return tick != 0; }
    [[nodiscard]] bool valid() const noexcept { return moved() ? last != 0 : !last && !turn; }
};

// A zombie or one of its kin and the turtle eggs that it looks for
// (egg_raid.hpp). Empty until its first turn.
struct EggVisit {
    enum class Stage : std::uint8_t { none, waiting, going, trampling };
    static constexpr std::uint16_t longest_wait = 400;
    static constexpr std::uint8_t most_steps = 62;
    BlockPos nest{};       // while it goes there or is there
    std::uint16_t turns{}; // until it looks again, or since it last planned its way
    std::uint8_t steps{};  // on the nest; on the way 1: that ended short of the nest, 2: it lands first
    Stage stage{};
    bool operator==(const EggVisit&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        if (stage > Stage::trampling || (stage != Stage::waiting && stage != Stage::going && turns) || turns > longest_wait) return false;
        if (stage == Stage::going && (turns >= 40 || steps > 2)) return false;
        if (stage < Stage::going) return nest == BlockPos{} && !steps;
        return steps < most_steps && contracts::within_border(nest) && nest.y >= -4096 && nest.y < 4096;
    }
};

// Shared by all records, including saved and returning entities.
// Player identity survives a transfer or a reconnect. A creature seat
// names a runtime entity in the same dimension as its hull.
struct BoatSeat {
    contracts::PlayerKey player{};
    contracts::EntityId creature{};
    [[nodiscard]] bool occupied() const noexcept { return player != contracts::PlayerKey{} || creature.value; }
    bool operator==(const BoatSeat&) const = default;
};

// Whoever rides a body beyond the seats that its kind keeps itself, in the
// order in which they sit. The seats of boats, minecarts, player mounts,
// skeleton horses and ravagers stay with their kind and come before these.
struct RiderList {
    static constexpr std::size_t most = 64;    // riders of one body, and bodies that leave with a player
    static constexpr std::size_t deepest = 32; // bodies above the lowest carrier
    std::vector<BoatSeat> seats{};
    [[nodiscard]] bool valid(contracts::EntityId self) const noexcept;
    bool operator==(const RiderList&) const = default;
};

// Flags of a saved entity that the payload of its kind has no place for.
struct EntityExtras {
    enum Flag : std::uint8_t { silent = 1, glowing = 2, invulnerable = 4, weightless = 8 };
    std::uint8_t flags{};
    // The flags that this record keeps for a kind.
    [[nodiscard]] static constexpr std::uint8_t kept(EntityKind kind) noexcept {
        using enum EntityKind;
        switch (kind) {
        case minecart: case primed_tnt: case falling_block: case experience_orb: case arrow: case trident:
        case snowball: case egg: case ender_pearl: case splash: case experience_bottle:
            return silent | glowing | invulnerable | weightless;
        case item: return silent | glowing | invulnerable;
        default: return 0;
        }
    }
    [[nodiscard]] bool active() const noexcept { return flags != 0; }
    bool operator==(const EntityExtras&) const = default;
};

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
    CreatureContact contact{};
    // Signed tracked value, including the overflow observed in powder snow.
    std::int32_t frozen_ticks{};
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
    // Whether an item moved through blocks in its last tick, out of one it was
    // in; pistons then push it through them too in the same tick. It means
    // nothing between ticks: neither saved nor compared.
    struct Passing {
        bool on{};
        bool operator==(const Passing&) const noexcept { return true; }
    } passing{};
    std::uint64_t own_random{};
    // How far pistons have pushed it in the tick `piston_tick` (at most 0.51
    // on each axis in one tick).
    Tick piston_tick{};
    Vec3 piston_push{};
    // Saved with a chunk that loaded again: the tick it comes back, under a
    // new id (0: it is in the level).
    Tick returns{};
    // Gateways pick a visitor after movement and resolve it before
    // the following turn. Items already carry their own portal timer.
    std::optional<BlockPos> gateway_cell{};
    std::uint16_t gateway_wait{};
    PortalContactKind contact_kind{};
    SectionPlace place{};
    // The tick from which the sound of its kind grows likelier with every
    // tick (voices.hpp). Zero until the first turn after a birth or a load.
    Tick voice{};
    EggVisit egg_visit{};
    [[nodiscard]] bool in_transit() const noexcept { return gateway_cell.has_value() || gateway_wait; }
    [[nodiscard]] bool valid_transit() const noexcept {
        if (contact_kind > PortalContactKind::gateway || (contact_kind != PortalContactKind::unrecorded && !gateway_cell)) return false;
        if (gateway_cell) return !gateway_wait && contracts::within_border(*gateway_cell) &&
            gateway_cell->y >= -4096 && gateway_cell->y < 4096;
        return gateway_wait <= 300 && (!gateway_wait || kind != EntityKind::item);
    }
    FootstepState footsteps{};
    ActorState<contracts::LocatorSettings> locator{};
    // Command tags of a kind whose payload has no list of its own. Always
    // empty for the other kinds: Entity::tags() reads whichever applies.
    EntityTags labels{};
    ActorState<RiderList> aboard{};
    ActorState<EntityExtras> extras{};
    [[nodiscard]] bool extra(EntityExtras::Flag flag) const noexcept { return extras.read().flags & flag; }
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
    bool cancel_drop{}, drop_item{true};
    bool operator==(const FallingPayload&) const = default;
};
struct TntPayload {
    std::int32_t fuse{};
    // The player or creature that lit it, if one did (v15).
    entity::Uuid lit_by{};
    bool operator==(const TntPayload&) const = default;
};
// Player shots use persistent player identities. Dispensers and
// command summons carry explicit ownerless launch records.
struct PlayerArrow {
    contracts::PlayerKey owner;
    bool creative_only{};
    bool critical{};
    std::uint8_t shake{};
    float yaw{}, pitch{};
    bool left_owner{};
    std::uint8_t power{}, punch{};
    // A summoned arrow may have no thrower or weapon. Keep a saved air
    // block distinct from a missing impact until a real contact replaces it.
    bool ownerless : 1 {};
    bool pickup_disabled : 1 {};
    bool recorded_air : 1 {};
    // A 1.21.8 dispenser copies custom_data onto the actor. A direct
    // summon can have the same ammunition without that copy.
    bool copies_data : 1 {};
    // Player and mob launchers never coexist. Keep their UUID halves
    // in the same slot and select the domain before any owner lookup.
    bool mob : 1 {};
    void set_mob_owner(entity::Uuid id) noexcept {
        owner = {id.high, id.low};
        ownerless = false;
        mob = true;
    }
    [[nodiscard]] entity::Uuid mob_owner() const noexcept {
        return mob && !ownerless ? entity::Uuid{owner.hi, owner.lo} : entity::Uuid{};
    }
    [[nodiscard]] contracts::PlayerKey player_owner() const noexcept {
        return !mob && !ownerless ? owner : contracts::PlayerKey{};
    }
    [[nodiscard]] static bool has_data(const contracts::ComponentPatch&) noexcept;
    // Keep the complete stack. An empty stack is an ordinary single
    // arrow. Uncollectable summons can retain more than an inventory
    // stack, but effects always apply once per projectile.
    contracts::ItemStack projectile{};
    [[nodiscard]] contracts::ItemStack effect_item() const {
        auto unit = projectile;
        if (ownerless && (pickup_disabled || creative_only) && unit.count > 1) unit.count = 1;
        return unit;
    }
    // A bow or crossbow at its pre-shot wear. Old bow shots have no
    // weapon. Old crossbow shots have a weapon but no launch history.
    contracts::ItemStack weapon{};
    std::uint8_t pierce{};
    bool has_origin{}, launched{};
    // On 1.21.4 the initial Fire is -1. Water and expired flames
    // leave zero. Both represent a non-burning arrow in simulation.
    bool extinguished{};
    // Air denotes no recorded hit. The most recent impact state survives
    // block replacement and detachment until the next block hit.
    BlockState last_impact{};
    // Targets already pierced cannot be hit again on a later flight tick.
    std::vector<EntityId> pierced{};
    std::vector<contracts::PlayerKey> pierced_players{};
    // The wire and NBT preserve all eight bits. Only positive signed
    // levels grant penetration.
    [[nodiscard]] bool piercing() const noexcept { return pierce != 0 && pierce < 128; }
    bool operator==(const PlayerArrow&) const = default;
};
struct ArrowPayload {
    bool in_ground{};
    std::int32_t life{}, fire{};
    // Glowing ticks on impact. Only a spectral arrow can override 200.
    std::int32_t spectral_duration{200};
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
    // Summons and dispensers can launch these projectiles without a
    // thrower. Ownerless records, creature splashes and player-thrown
    // lingering potions carry the official HasBeenShot bit.
    bool ownerless{}, launched{};
    // In 769 an already launched summon may still have Fire:0s before
    // its first turn. Ordinary launched projectiles have Fire:-1s.
    bool extinguished{};
    [[nodiscard]] bool valid_origin(entity::Uuid mob = {}, bool lingering = false) const noexcept {
        if (lingering && !ownerless)
            return mob == entity::Uuid{} && owner != contracts::PlayerKey{} && (launched || !extinguished);
        if (mob != entity::Uuid{})
            return !ownerless && owner == contracts::PlayerKey{} && (launched || !extinguished);
        if (!ownerless) return owner != contracts::PlayerKey{} && !launched && !extinguished;
        // The summon command can set LeftOwner independently of HasBeenShot.
        return owner == contracts::PlayerKey{} && (launched || !extinguished);
    }
    [[nodiscard]] bool supports(int protocol) const noexcept {
        const auto& patch = projectile.components;
        return (protocol == 769 || protocol == 772) && (!extinguished || protocol == 769) &&
               (patch.empty() || patch.protocol() == protocol);
    }
    bool operator==(const SnowballThrow&) const = default;
};
struct SnowballPayload {
    std::optional<SnowballThrow> thrown{};
    entity::Uuid caster{};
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
// Projectiles and infected residents share the optional tag section in
// the entity record. Tridents store tags in their own payload under 131.
[[nodiscard]] constexpr bool ordinary_undead_tags(EntityKind kind) noexcept {
    using enum EntityKind;
    return kind == zombie || kind == drowned || kind == husk ||
           kind == skeleton || kind == wither_skeleton || kind == stray || kind == bogged;
}

[[nodiscard]] constexpr bool has_separate_tag_slot(EntityKind kind) noexcept {
    if (ordinary_undead_tags(kind)) return true;
    if (kind == EntityKind::zombie_villager || kind == EntityKind::zombified_piglin) return true;
    return kind == EntityKind::arrow || kind == EntityKind::firework_rocket || kind == EntityKind::snowball ||
           kind == EntityKind::egg || kind == EntityKind::experience_bottle || kind == EntityKind::ender_pearl ||
           kind == EntityKind::splash;
}

// An owned throw uses exactly one persistent namespace. A summon without
// a thrower has a separate marker so a lost UUID cannot turn into a summon.
// The initial discharge and subsequent flashes share the same identity.
// The signed age also represents idle ticks between flashes.
using CrystalPayload = contracts::CrystalSummon;

struct LightningPayload {
    float yaw{};
    std::int8_t life{2};
    std::uint8_t flashes{};
    bool visual{};
    // For the advancements of the few ticks a bolt lasts. Neither is state:
    // a restored bolt starts without them.
    contracts::PlayerKey cause{};
    std::uint16_t fires{};
    bool operator==(const LightningPayload& o) const noexcept {
        return yaw == o.yaw && life == o.life && flashes == o.flashes && visual == o.visual;
    }
};

struct TridentPayload {
    contracts::PlayerKey owner{};
    entity::Uuid mob_owner{};
    ItemStack projectile{};
    BlockState last_impact{};
    std::int32_t life{}, fire{};
    float yaw{}, pitch{};
    std::uint8_t shake{}, pickup{}; // pickup 0 disallowed, 1 allowed, 2 creative only
    std::uint8_t embedded_ticks{}; // consecutive resting turns, capped at five, reset on release
    bool left_owner{}, in_ground{}, dealt_damage{}, launched{}, returning{};
    bool ownerless{};
    EntityTags tags{};
    bool operator==(const TridentPayload&) const = default;
};
struct FireworkRocketPayload {
    contracts::PlayerKey owner{};
    ItemStack projectile{};
    bool angled{}, left_owner{};
    float yaw{}, pitch{};
    std::int32_t life{}, lifetime{};
    std::uint16_t explosions{};

    // Summons can set HasBeenShot independently of Life and use a
    // shorter fuse than an item launch. Store only exceptions to the
    // original rocket representation.
    struct Launch {
        std::int16_t fire{};
        bool launched{};
        bool operator==(const Launch&) const = default;
    };
    std::optional<Launch> launch{};
    // A handheld air boost follows its player while this link exists.
    bool attached{};
    [[nodiscard]] Launch flight(int protocol) const noexcept;
    void set_flight(int protocol, Launch) noexcept;
    [[nodiscard]] bool needs_launch(int protocol, Launch) const noexcept;
    bool operator==(const FireworkRocketPayload&) const = default;
};
struct SplashPayload {
    // Always retain one complete potion, including an unmodified bottle.
    std::optional<SnowballThrow> thrown{};
    // In 772 the actor type, independent of the carried stack, decides
    // whether to form a lingering cloud on impact.
    bool in_water{}, lingering{};
    // Keep the persistent creature identity across rekeys and unloaded columns.
    [[nodiscard]] entity::Uuid mob_owner() const noexcept { return caster_.read(); }
    void set_mob_owner(entity::Uuid owner) {
        if (owner == entity::Uuid{}) caster_ = {};
        else caster_.edit() = owner;
    }
    bool operator==(const SplashPayload&) const = default;
private:
    ActorState<entity::Uuid> caster_{};
};
struct EnderPearlPayload {
    // Player throws retain the persistent key across levels. A summoned
    // ownerless pearl cannot carry a ticket or cause a player teleport.
    // An empty item denotes an ordinary pearl.
    std::optional<SnowballThrow> thrown{};
    bool in_water{};
    // Turns until renewal in this chunk. Zero requests a new ticket.
    static constexpr std::uint8_t renew_after = 39;
    // The first renewal after the flight entered another column.
    static constexpr std::uint8_t renew_after_entry = 40;
    std::uint8_t ticket_delay{};
    bool operator==(const EnderPearlPayload&) const = default;
};
// Successful player contacts can qualify a later environmental death
// for experience through the 99th completed creature turn.
inline constexpr std::uint8_t player_credit_ticks = 100;

// The active portion of the release servers' signed short Fire field.
inline constexpr std::uint16_t max_creature_fire = 32767;

// A dry-ground excursion uses the actor's active tick counter. A column
// that merely stops simulating must not spend the route's time budget.
struct GroundRoam {
    static constexpr std::uint32_t limit = 120;
    // A creature that beats at a door stays there. The goal is then the cell
    // of the lower half, and it has beaten since `started`.
    static constexpr std::uint8_t beating = 5;
    static constexpr std::uint32_t longest_beating = 250;
    static constexpr std::uint8_t arm_ticks = 7;
    BlockPos goal{};
    std::uint32_t started{};
    // Row-major X/Z offset in the surrounding 3x3 cells. Zero requests
    // replanning. A creature at a door has five, or nine more than the ticks
    // that its arm still swings.
    std::uint8_t heading{};
    [[nodiscard]] bool at_door() const noexcept { return heading == beating || heading > 9; }
    [[nodiscard]] bool valid(std::uint32_t now) const noexcept {
        return now - started <= (at_door() ? longest_beating : limit) && heading <= 9 + arm_ticks &&
               contracts::within_border(goal) && goal.y >= -4096 && goal.y <= 4096;
    }
    bool operator==(const GroundRoam&) const = default;
};

// A target is a player identity, never a session or runtime entity number.
// A stale target can survive a save and is checked against the live roster.
struct HostileActivity {
    contracts::PlayerKey target{};
    float last_hit{};
    std::uint16_t idle_ticks{};
    std::uint8_t attack_delay{}, unseen{}, search_delay{}, waypoint{};
    std::uint16_t arrow_fire{};
    // A creature in place of the player: a UUID, never a reusable run id.
    // Ground creatures keep theirs in GroundMobPayload instead.
    entity::Uuid victim{};
    [[nodiscard]] bool hunting() const noexcept { return target != contracts::PlayerKey{} || victim != entity::Uuid{}; }
    [[nodiscard]] bool valid(float maximum, std::uint8_t hurt_time, std::uint8_t pace = 20) const noexcept {
        return last_hit >= 0.f && last_hit <= maximum && !std::signbit(last_hit) &&
               (!last_hit || hurt_time) && idle_ticks <= 601 && attack_delay <= pace &&
               unseen <= 60 && search_delay <= 10 && waypoint <= 9 && arrow_fire <= max_creature_fire &&
               (hunting() || (!unseen && !waypoint)) &&
               (target == contracts::PlayerKey{} || victim == entity::Uuid{});
    }
    bool operator==(const HostileActivity&) const = default;
};
using EndermiteActivity = HostileActivity;

// Slot order matches the player equipment registry.
// Chances remain independent of the item occupying a slot.
struct UndeadProfile {
    std::array<ItemStack, 6> equipment{};
    std::array<float, 6> drop_chances{};
    std::optional<double> follow_bonus{}, knockback_bonus{}, reinforcements{};

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool compatible(std::int32_t protocol) const noexcept;
    bool operator==(const UndeadProfile&) const noexcept;
};

// Unranked mobs without tags, gear or modifiers have no allocation. Mutable
// copies are installed as a whole so the previous snapshot stays valid.
class UndeadLoadout {
public:
    [[nodiscard]] const UndeadProfile& get() const noexcept;
    [[nodiscard]] bool present() const noexcept;
    [[nodiscard]] bool set(UndeadProfile profile);
    [[nodiscard]] std::uint64_t arrival() const noexcept;
    void set_arrival(std::uint64_t value);
    [[nodiscard]] const EntityTags& tags() const noexcept;
    void set_tags(EntityTags);
    bool operator==(const UndeadLoadout& other) const noexcept {
        return state_ == other.state_ || (arrival() == other.arrival() && get() == other.get() && tags() == other.tags());
    }
private:
    // Preserve the compact inline hostile payload. A rank without a
    // loadout has no equipment record and cannot change drop behavior.
    struct State;
    std::shared_ptr<const State> state_;
};

using ZombieProfile = UndeadProfile;
using ZombieLoadout = UndeadLoadout;

// The common payload holds only fields shared by both families.
// Each record keeps its own kind, body dimensions and conversion rules.
struct UndeadPayload {
    HostileActivity activity{};
    UndeadLoadout loadout{};
    // Remember the source order of materialized Anvil attributes. Missing
    // attributes may be added later by equipment or effects.
    std::array<std::uint8_t, 7> attributes{};
    bool cooled{};
    [[nodiscard]] bool archived() const noexcept { return cooled || spawn_guard || attributes.front(); }
    float yaw{}, pitch{}, head_yaw{}, health{20.f};
    std::uint8_t hurt_time{}, death_time{}, player_credit{}, restored_hurt{};
    // A trap spawn accepts a stronger hit without starting the normal
    // hurt animation. The two timers never run at the same time.
    std::uint8_t spawn_guard{};
    [[nodiscard]] bool protected_hit() const noexcept { return hurt_time || spawn_guard; }
    void age_wound() noexcept {
        if ((spawn_guard && !--spawn_guard) || (hurt_time && !--hurt_time)) activity.last_hit = 0;
    }
    // Entry order among players and loot-collecting mobs in this section.
    // Zero is the first rank and the default for older saves.
    [[nodiscard]] std::uint64_t arrival() const noexcept { return loadout.arrival(); }
    void set_arrival(std::uint64_t value) { loadout.set_arrival(value); }
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{};
    bool can_pick_up_loot{}, aggressive{};
    bool silent : 1 {}, glowing : 1 {}, invulnerable : 1 {};
    [[nodiscard]] bool has_extra_flags() const noexcept { return silent || glowing || invulnerable; }
    bool operator==(const UndeadPayload&) const = default;
};

// Water exposure and conversion are separate clocks. Minus one means
// the corresponding countdown has not started.
struct ZombiePayload : UndeadPayload {
    std::int32_t in_water_time{-1}, conversion_time{-1};
    bool baby{}, can_break_doors{};
    // Only an armed drowned with a live attack goal can have these.
    std::uint8_t throw_delay{}, sight_ticks{};
    [[nodiscard]] double eyes() const noexcept { return baby ? .93f : 1.74f; }
    [[nodiscard]] double speed() const noexcept { return static_cast<double>(.23f) * (baby ? 1.5 : 1.); }
    bool operator==(const ZombiePayload&) const = default;
};

// A distinct variant alternative keeps the disk kind and the active
// payload inseparable, while combat and equipment use the same fields.
struct DrownedPayload : ZombiePayload {};
struct HuskPayload : ZombiePayload {};

// The grievance retains the player's identity even while the player
// cannot be targeted. A pending hit is resolved on the next AI turn.
struct PiglinAnger {
    contracts::PlayerKey angry_at{};
    std::int32_t anger_time{};
    std::uint8_t sound_delay{}, alert_delay{};
    bool pending{}, angry_speed{};
    [[nodiscard]] bool valid() const noexcept {
        if (anger_time < 0 || sound_delay > 20 || alert_delay > 160) return false;
        if ((anger_time || pending) != (angry_at != contracts::PlayerKey{})) return false;
        return anger_time || (!sound_delay && !alert_delay && !angry_speed);
    }
    bool operator==(const PiglinAnger&) const = default;
};

[[nodiscard]] constexpr bool bucket_amphibian(EntityKind kind) noexcept {
    return kind == EntityKind::axolotl || kind == EntityKind::tadpole;
}

[[nodiscard]] constexpr contracts::FishSpecies fish_species(EntityKind kind) noexcept {
    using enum contracts::FishSpecies;
    switch (kind) {
    case EntityKind::cod: return cod;
    case EntityKind::salmon: return salmon;
    case EntityKind::tropical_fish: return tropical_fish;
    case EntityKind::pufferfish: return pufferfish;
    default: return none;
    }
}

[[nodiscard]] constexpr EntityKind fish_kind(contracts::FishSpecies species) noexcept {
    using enum EntityKind;
    switch (species) {
    case contracts::FishSpecies::cod: return cod;
    case contracts::FishSpecies::salmon: return salmon;
    case contracts::FishSpecies::tropical_fish: return tropical_fish;
    case contracts::FishSpecies::pufferfish: return pufferfish;
    default: return EntityKind{};
    }
}

// An active fish path uses block coordinates. A leader reference lasts
// only for the current loaded lifetime and is rechecked before following.
enum class FishGoal : std::uint8_t { idle, wander, follow, flee, panic };
struct FishActivity {
    EntityId leader{};
    BlockPos target{}, waypoint{};
    float speed{};
    FishGoal goal{};
    std::uint8_t path_ticks{}, repath_ticks{}, school_delay{};

    bool operator==(const FishActivity&) const = default;
    [[nodiscard]] bool present() const noexcept { return *this != FishActivity{}; }
    [[nodiscard]] bool valid(contracts::FishSpecies species) const noexcept;
};

// The configured fuse is signed. Progress only counts completed live
// turns and can unwind while the target moves away. Explicit ignition
// is independent of both the progress and the targeting goal.
enum class FishingState : std::uint8_t { flying, hooked, bobbing };

// A line belongs to a player, not to a particular hand or rod. A collision
// selects its target one turn before the line becomes stationary.
struct FishingPayload {
    contracts::PlayerKey owner{}, target_player{};
    EntityId target{};
    float yaw{}, pitch{}, angle{};
    std::uint16_t wait{}, approach{}, nibble{}, ground_ticks{};
    std::uint8_t out_of_water{}, luck{}, lure{};
    FishingState state{};
    bool open_water{true}, left_owner{}, submerged{};
    [[nodiscard]] bool attached() const noexcept { return target.value || target_player != contracts::PlayerKey{}; }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const FishingPayload&) const = default;
};

struct CloudVictim {
    // Players use their stable key. Mobs use the current running ID in low.
    std::uint64_t high{}, low{};
    std::uint16_t until{};
    bool player{};
    bool operator==(const CloudVictim&) const = default;
};

// Acceleration follows the current velocity. Water drag uses the
// previous contact and is independent of the displayed fire ticks.
struct FireballPayload {
    ActorState<contracts::BulletGuidance> guidance{};
    entity::Uuid owner{};
    contracts::ItemStack item{};
    EntityTags tags{};
    double acceleration{.1};
    float yaw{}, pitch{};
    std::int16_t fire{};
    std::uint8_t power{};
    bool launched{}, left_owner{}, in_water{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{};

    [[nodiscard]] bool valid(EntityKind) const noexcept;
    bool operator==(const FireballPayload&) const = default;
};

enum class DragonCloud : std::uint8_t { none, impact, perched };
struct ExhibitPayload {
    contracts::Exhibit object{};
    EntityTags tags{};
    std::int16_t fire{};
    [[nodiscard]] bool valid(EntityKind k) const noexcept {
        return exhibit_kind(k) && object.valid(exhibit_type(k));
    }
    bool operator==(const ExhibitPayload&) const = default;
};

struct HangingPayload {
    contracts::WallObject object{};
    EntityTags tags{};
    std::int16_t fire{};
    std::uint8_t support_ticks{};
    [[nodiscard]] bool valid(EntityKind kind) const noexcept {
        return hanging_kind(kind) && support_ticks <= 100 && object.valid(kind == EntityKind::painting);
    }
    bool operator==(const HangingPayload&) const = default;
};

struct FangPayload {
    entity::Uuid owner{};
    EntityTags tags{};
    std::int32_t warmup{};
    std::int16_t fire{};
    // Native archives keep the signed delay. A live checkpoint also
    // preserves elapsed open time so restoration cannot replay a bite.
    std::uint8_t active{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(pitch) <= 90.f && active <= 22 &&
               (!active || warmup <= -static_cast<int>(active));
    }
    bool operator==(const FangPayload&) const = default;
};

struct EyePayload {
    ItemStack item{};
    EntityTags tags{};
    contracts::Vec3 aim{};
    std::int16_t fire{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{}, survives{}, guided{};
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const EyePayload&) const = default;
};

struct OminousItemPayload {
    ItemStack item{};
    EntityTags tags{};
    // The item releases when tick_count reaches the fixed threshold.
    std::int64_t after{};
    std::int16_t fire{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{};
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const OminousItemPayload&) const = default;
};

struct LingeringCloud {
    // Only the potion contents and duration scale survive impact.
    ItemStack potion{};
    contracts::PlayerKey owner{};
    std::uint32_t color{};
    bool operator==(const LingeringCloud&) const = default;
};

// Creeper clouds shrink on each contact. Dragon breath has a fixed
// dose, with a separate lifetime for an impact and a perching attack.
// The lifetime follows Age even when a column returns with a fresh tick count.
struct AreaCloudPayload {
    std::vector<effects::Effect> effects{};
    std::vector<CloudVictim> victims{};
    float radius{2.5f};
    std::uint16_t age{};
    static constexpr std::uint16_t wait = 10, duration = 300, interval = 5, cooldown = 20;
    static constexpr float decay = -2.5f / duration, on_use = -.5f;
    DragonCloud dragon_mode{};
    entity::Uuid dragon_owner{};
    ActorState<LingeringCloud> potion{};
    static constexpr float potion_decay = -.005f;
    [[nodiscard]] bool lingering() const noexcept { return potion.read() != LingeringCloud{}; }
    [[nodiscard]] bool dragon_breath() const noexcept { return dragon_mode != DragonCloud::none; }
    [[nodiscard]] unsigned wait_ticks() const noexcept { return dragon_breath() ? 20 : wait; }
    [[nodiscard]] unsigned lifetime() const noexcept {
        return wait_ticks() + (lingering() ? 600 : dragon_mode == DragonCloud::perched ? 200 :
                               dragon_mode == DragonCloud::impact ? 600 : duration);
    }
    [[nodiscard]] bool waiting() const noexcept { return age && age < wait_ticks(); }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const AreaCloudPayload&) const = default;
};

// Ground mobs share motion, target and injury state. Each
// species keeps its own behavior, checkpoint order and health bounds.
struct HostileMobPayload {
    HostileActivity activity{};
    std::optional<double> follow_bonus{};
    EntityTags tags{};
    float yaw{}, pitch{}, head_yaw{}, health{20.f};
    std::uint8_t hurt_time{}, death_time{}, player_credit{};
    // A trap spawn accepts a stronger hit without starting the normal
    // hurt animation. The two timers never run at the same time.
    std::uint8_t spawn_guard{};
    [[nodiscard]] bool protected_hit() const noexcept { return hurt_time || spawn_guard; }
    void age_wound() noexcept {
        if ((spawn_guard && !--spawn_guard) || (hurt_time && !--hurt_time)) activity.last_hit = 0;
    }
    bool no_ai : 1 {}, no_gravity : 1 {}, persistent : 1 {}, left_handed : 1 {};
    bool silent : 1 {}, invulnerable : 1 {}, glowing : 1 {};

    [[nodiscard]] bool valid_body(float maximum, std::uint8_t pace = 20) const noexcept;
    bool operator==(const HostileMobPayload&) const = default;
};

// Size is the physical multiplier. The on-disk Size tag is one less.
// A zero multiplier is reserved for ground species without a size.
struct SlimeState {
    std::uint8_t size{}, jump_delay{}, turn_delay{};
    bool was_on_ground{};

    [[nodiscard]] constexpr float maximum() const noexcept {
        return size >= 32 ? 1024.f : static_cast<float>(size * size);
    }
    bool operator==(const SlimeState&) const = default;
};

struct CatState {
    contracts::CatProfile profile{};
    entity::Uuid mate{};
    std::uint8_t courtship{}, follow_delay{}, flee_ticks{};
    bool sitting_pose{}, crouching{}, sprinting{};
    std::uint8_t restored_hurt{};
    bool speed_attribute{}, cooled{};
    bool operator==(const CatState&) const = default;
};

// Finite memory clocks store TTL + 1. A saved TTL of zero survives
// through the current turn and is distinct from an absent memory.
struct BreezeState {
    std::optional<contracts::BlockPos> landing;
    std::uint16_t jump_cooldown{};
    std::uint8_t shoot{}, charging{}, recovering{}, shoot_cooldown{}, inhaling{};
    std::uint8_t sliding{}, restored_hurt{};
    bool speed_attribute{}, cooled{};
    // Both attribute orders occur among saved breezes of one release.
    bool reversed_attributes{};
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const BreezeState&) const = default;
};

enum class WitchDrink : std::uint8_t { none, water_breathing, fire_resistance, healing, swiftness };

struct WitchState {
    WitchDrink drink{};
    std::uint8_t remaining{}, next_throw{}, seen{};
    bool can_join_raid{};
    std::uint8_t restored_hurt{};
    bool speed_attribute{}, cooled{};
    [[nodiscard]] bool drinking() const noexcept { return drink != WitchDrink::none; }
    bool operator==(const WitchState&) const = default;
};

// Burst progress and a ghast's aerial course are local to a loaded
// incarnation. Explosion power is part of the external entity record.
struct AirborneAttack {
    std::optional<contracts::Vec3> destination{};
    float height_offset{};
    std::uint8_t power{}, volley{}, next_shot{}, height_delay{}, move_delay{};
    std::int8_t charge{};
    // External living records distinguish the pre-tick speed list
    // and (in 769) an initial Fire of zero from the cooled value.
    std::uint8_t restored_hurt{};
    bool speed_attribute{}, cooled{};

    [[nodiscard]] bool valid(EntityKind kind, bool no_ai) const noexcept;
    [[nodiscard]] bool charging() const noexcept { return volley || charge > 10; }
    bool operator==(const AirborneAttack&) const = default;
};

// A stare can be pending before the mob actually attacks. The two
// flags are independently visible, even when the carried block is air.
struct EndermanState {
    BlockState carried{};
    std::uint8_t gaze_ticks{}, chase_ticks{};
    bool stared{}, aggressive{};
    // Anvil stores the visible wound only, without the damage guard.
    std::uint8_t restored_hurt{};
    bool operator==(const EndermanState&) const = default;
};

// Unlike a current player target, anger survives losing sight of
// the player. A non-player target is a UUID, never a reusable run id.
struct GroundMobPayload : HostileMobPayload {
    entity::Uuid victim{};
    contracts::PlayerKey angry_at{};
    std::uint16_t anger_time{};
    std::uint8_t wake_ticks{};
    bool player_created{};
    SlimeState slime{};
    EndermanState enderman{};
    WardenRecord warden{};

    [[nodiscard]] const EquipmentState& equipped() const noexcept { return read_role<EquipmentRecord>().read(); }
    EquipmentState& edit_equipped() { return edit_role<EquipmentRecord>().edit(); }
    [[nodiscard]] const VillageState& villager() const noexcept { return read_role<VillageRecord>().read(); }
    VillageState& edit_villager() { return edit_role<VillageRecord>().edit(); }
    [[nodiscard]] const CatState& cat() const noexcept { return read_role<CatState>(); }
    CatState& edit_cat() { return edit_role<CatState>(); }
    [[nodiscard]] const BreezeState& breeze() const noexcept { return read_role<BreezeState>(); }
    BreezeState& edit_breeze() { return edit_role<BreezeState>(); }
    [[nodiscard]] const WitchState& witch() const noexcept { return read_role<WitchState>(); }
    WitchState& edit_witch() { return edit_role<WitchState>(); }
    [[nodiscard]] const AirborneAttack& airborne() const noexcept { return read_role<AirborneAttack>(); }
    AirborneAttack& edit_airborne() { return edit_role<AirborneAttack>(); }

    [[nodiscard]] bool valid(EntityKind) const noexcept;
    bool operator==(const GroundMobPayload&) const = default;

private:
    // Only one role can be active. Adding another species does not
    // enlarge every entity or allocate for unrelated species.
    using Role = std::variant<AirborneAttack, WitchState, CatState, BreezeState, VillageRecord, EquipmentRecord>;
    ActorState<Role> role_{};
    template<class T>
    [[nodiscard]] const T& read_role() const noexcept {
        static const T empty{};
        const auto* value = std::get_if<T>(&role_.read());
        return value ? *value : empty;
    }
    template<class T>
    T& edit_role() {
        auto& role = role_.edit();
        if (auto* value = std::get_if<T>(&role)) return *value;
        return role.emplace<T>();
    }
};

struct SpiderPayload : HostileMobPayload {
    bool climbing{};
    SpiderPayload() { health = 16.f; }
    [[nodiscard]] bool valid(EntityKind) const noexcept;
    bool operator==(const SpiderPayload&) const = default;
};

struct CreeperPayload : HostileMobPayload {
    std::int16_t fuse{30};
    std::uint16_t swell{};
    std::int8_t swell_dir{-1};
    std::uint8_t explosion_radius{3};
    bool powered{}, ignited{};

    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const CreeperPayload&) const = default;
};

// Payload rules know the limit of the kind only. A creature whose saved
// attribute allows more, `raised`, passes them with its health set aside.
template<class Body, class Rule>
[[nodiscard]] bool sound_body(const Body& body, float raised, Rule&& rule) {
    if (!(body.health > 1.f && body.health <= raised)) return rule(body);
    auto ordinary = body;
    ordinary.health = 1.f;
    return rule(ordinary);
}

struct FishPayload {
    // The release item stores the fish's health and individual flags.
    // The native actor additionally keeps its pose and transient clocks.
    std::optional<double> follow_bonus{};
    float yaw{}, pitch{}, head_yaw{}, health{3.f}, last_hit{};
    std::int32_t variant{};
    std::int16_t fire{}; // 769 extinguished in water uses -1
    std::uint16_t idle_ticks{};
    std::uint8_t hurt_time{}, death_time{}, player_credit{}, restored_hurt{};
    std::uint8_t puff{}, inflate_ticks{}, deflate_ticks{};
    bool from_bucket{}, no_ai{}, no_gravity{}, persistent{}, left_handed{};
    bool silent{}, invulnerable{}, glowing{};
    // Keep explicit movement speed and legacy empty drop chances
    // independently of the current AI and equipped state.
    bool speed_attribute{}, zero_chances{};
    EntityTags tags{};

    FishActivity activity{};

    [[nodiscard]] bool valid(contracts::FishSpecies species) const noexcept;
    bool operator==(const FishPayload&) const = default;
};

struct ZombieVillagerPayload : ZombiePayload {
    VillageRecord resident{};
    bool operator==(const ZombieVillagerPayload&) const = default;
};

struct ZombifiedPiglinPayload : ZombiePayload {
    PiglinAnger anger{};
    bool operator==(const ZombifiedPiglinPayload&) const = default;
};

// Sight and the bow draw advance independently of the attack cooldown.
// Only ordinary skeletons track transformation in powder snow.
struct SkeletonPayload : UndeadPayload {
    std::int32_t in_snow_time{-1}, conversion_time{-1};
    std::uint8_t draw{}, shot_delay{}, sight_ticks{};
    bool sheared{};
    bool operator==(const SkeletonPayload&) const = default;
};

struct WitherSkeletonPayload : SkeletonPayload {};
struct StrayPayload : SkeletonPayload {};
struct BoggedPayload : SkeletonPayload {
    BoggedPayload() { health = 16.f; }
};

[[nodiscard]] constexpr contracts::SkeletonSpecies skeleton_species(EntityKind kind) noexcept {
    switch (kind) {
    case EntityKind::skeleton: return contracts::SkeletonSpecies::skeleton;
    case EntityKind::wither_skeleton: return contracts::SkeletonSpecies::wither_skeleton;
    case EntityKind::stray: return contracts::SkeletonSpecies::stray;
    case EntityKind::bogged: return contracts::SkeletonSpecies::bogged;
    default: return contracts::SkeletonSpecies::none;
    }
}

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
// All variants share the collision box and movement of entity kind 6.
// An empty passenger cart retains its historical record without an extension.
enum class CartType : std::uint8_t { passenger, hopper, chest, spawner, furnace, tnt, command };

struct CartData {
    CartType type{};
    bool disabled{}; // a powered activator last disabled hopper collection
    bool reversed{}; // reversed hurt animation direction, independent of yaw
    std::uint8_t hurt{};
    float damage{};
    contracts::ComponentPatch name{};
    std::vector<ItemStack> slots{};
    std::optional<contracts::PassiveSpawner> cage{};
    contracts::CartDevice device{};
    DeferredLoot loot{};
    [[nodiscard]] static constexpr unsigned capacity(CartType kind) noexcept {
        return kind == CartType::hopper ? 5u : kind == CartType::chest ? 27u : 0u;
    }
    [[nodiscard]] bool valid() const;
    bool operator==(const CartData&) const = default;
};

// Snapshots may outlive the entity turn. Publish a fresh value only on
// a successful transaction, so a rejected click cannot mutate its source.
class CartRecord {
public:
    CartRecord() = default;
    explicit CartRecord(CartData value) : data_(std::make_shared<const CartData>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    const CartData& operator*() const noexcept { return *data_; }
    const CartData* operator->() const noexcept { return data_.get(); }
    [[nodiscard]] CartType type() const noexcept { return data_ ? data_->type : CartType::passenger; }
    bool operator==(const CartRecord& r) const noexcept {
        return data_ == r.data_ || (data_ && r.data_ && *data_ == *r.data_);
    }
private:
    std::shared_ptr<const CartData> data_;
};

// Presentation samples of a single tick. State is restartable without
// retaining this path or any viewer-specific tracking information.
struct CartStep {
    contracts::Vec3 position, velocity;
    float yaw{}, pitch{}, weight{};
    bool operator==(const CartStep&) const = default;
};
using CartPaths = std::map<std::pair<contracts::DimensionId, contracts::EntityId>, std::vector<CartStep>>;

struct BoatRide {
    std::array<BoatSeat, 2> seats{};
    std::array<std::uint8_t, 2> strokes{};
    std::uint8_t paddles{}, submerged{};
    [[nodiscard]] bool valid(bool chest) const noexcept;
    [[nodiscard]] bool active() const noexcept { return seats[0].occupied() || paddles || submerged; }
    // Whoever sits behind moves up, and nobody steers any more once the
    // front seat has changed.
    void vacate(std::size_t seat) noexcept;
    bool operator==(const BoatRide&) const = default;
};

struct MinecartPayload {
    bool in_water{};
    float yaw{};
    bool flipped{};
    CartRecord load{};
    float pitch{};
    ActorState<BoatRide> ride{};
    std::uint8_t input{};
    [[nodiscard]] bool valid_seat() const noexcept {
        const auto& r = ride.read();
        return r.valid(true) && !r.paddles && !r.submerged && input <= 15 &&
            (!input || r.seats[0].player != contracts::PlayerKey{}) &&
            (!r.active() || load.type() == CartType::passenger);
    }
    bool operator==(const MinecartPayload&) const = default;
};

struct BoatFittings {
    float pitch{};
    bool invulnerable{}, silent{}, glowing{}, no_gravity{}, name_visible{}, fresh_fire{};
    [[nodiscard]] bool present() const noexcept {
        return pitch != 0 || std::signbit(pitch) || invulnerable || silent || glowing ||
               no_gravity || name_visible || fresh_fire;
    }
    bool operator==(const BoatFittings&) const = default;
};

struct BoatPayload {
    std::uint8_t variant{}, status{};
    double last_dy{};
    float yaw{};
    BoatFittings fittings{};
    CartRecord load{};
    ActorState<BoatRide> ride{};
    [[nodiscard]] bool chest() const noexcept { return load.type() == CartType::chest; }
    [[nodiscard]] bool raft() const noexcept { return variant == 9; }
    [[nodiscard]] bool extended() const noexcept { return load || yaw != 0 || fittings.present(); }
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
        // Healing after a hit of the void leaves any loss, also none, while
        // the hurt window still runs.
        return !death_time;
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

// Only saddled pigs allocate a ride record. Keep the equipment drop
// chance after removing the saddle, as in the newer entity archive.
struct PigRide {
    ItemStack saddle{};
    contracts::PlayerKey rider{};
    std::uint16_t boost{}, remaining{};
    float drop{};
    bool silent{};

    [[nodiscard]] bool active() const noexcept { return *this != PigRide{}; }
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const PigRide&) const = default;
};

// What a farm animal does when nothing else calls (farm_leisure.hpp): it
// strolls, a young one keeps to an adult, and a hurt one runs. Empty for an
// animal that stands still and has had no player near for a while.
struct AnimalLeisure {
    enum class Way : std::uint8_t { none, stroll, follow, flight };
    static constexpr std::uint8_t company_turns = 100, walk_turns = 120, panic_turns = 39;
    BlockPos goal{};
    BlockPos step{};        // the next cell while it is under way
    std::uint8_t company{}; // turns it still strolls after the last player near
    std::uint8_t left{};    // turns this way may still take, or before the young look again for an adult
    std::uint8_t panic{};   // turns in which it still runs off after a blow
    bool under_way{};       // it has taken the first step
    Way way{};
    [[nodiscard]] bool present() const noexcept { return company || left || panic || way != Way::none; }
    void stop() noexcept { goal = step = {}; left = 0; under_way = false; way = Way::none; }
    [[nodiscard]] bool valid() const noexcept {
        if (way > Way::flight || company > company_turns || left > walk_turns || panic > panic_turns) return false;
        if (way == Way::none) return goal == BlockPos{} && step == BlockPos{} && !under_way;
        const auto fits = [](BlockPos p) { return contracts::within_border(p) && p.y >= -4096 && p.y <= 4096; };
        return fits(goal) && (under_way ? fits(step) : step == BlockPos{});
    }
    bool operator==(const AnimalLeisure&) const = default;
};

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
    AnimalLeisure leisure{};
    ActorState<PigRide> pig{};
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
    [[nodiscard]] bool valid_snow_contact(EntityKind kind) const noexcept {
        if (!snow_contact) return true;
        if (injury.hurt_time || injury.dead(kind) || *snow_contact > 10) return false;
        // A seat or a piston can end the motion of a still animal; its next
        // turn clears the contact.
        return *snow_contact || (fixed_profile() && !fixed_wound());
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
    // 769 keeps the live attacker until expiry or an actual entity
    // reload. Only the hurt timestamp survives an Anvil conversion.
    bool live_769{};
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
// A fence is persisted by block position. A player or another mob is
// persisted by UUID, never by the current runtime or connection id.
struct Leash {
    entity::Uuid holder{};
    std::optional<BlockPos> fence{};
    std::optional<BlockPos> home{};
    std::uint8_t missing{};
    std::uint8_t fence_age{};
    [[nodiscard]] bool valid() const noexcept {
        if (home && !contracts::within_border(*home)) return false;
        if (fence) return holder == entity::Uuid{} && contracts::within_border(*fence) && !missing && fence_age <= 102;
        return holder != entity::Uuid{} && missing <= 100 && !fence_age;
    }
    bool operator==(const Leash&) const = default;
};

struct EntityFields {
    std::optional<Leash> leash{};
    contracts::SavedAttributes attributes{};
    float raised_health{}; // livestock above the limit of its kind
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
    bool cancel_drop{}, drop_item{true};
    // Primed TNT: the ticks until it explodes.
    std::int32_t fuse{};
    entity::Uuid lit_by{};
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
    float cart_pitch{};
    std::uint8_t cart_input{};
    ItemRotation item_rotation{};
    std::optional<AnimalPayload> animal{};
    bool command_summon{};
    ItemPortalState item_portal{};
    bool item_no_gravity{};
    std::optional<contracts::PlayerKey> item_owner{};
    std::optional<entity::Uuid> item_thrower{};
    EntityTags projectile_tags{};
    contracts::ComponentPatch arrow_data{};
    std::optional<PlayerArrow> player_arrow{};
    double arrow_damage{2.0};
    std::int32_t spectral_duration{200};
    std::vector<effects::Effect> animal_effects{};
    // Uninjured livestock and endermites have no arrow-effect slot.
    std::vector<effects::Effect> splash_effects{};
    AnimalFractions animal_fractions{};
    AnimalAttacker animal_attacker{};
    AnimalEffectProfile animal_profile{};
    AnimalTraits animal_traits{};
    AnimalName animal_name{};
    std::optional<GroundRoam> roam{};
    std::optional<SnowballThrow> player_snowball{};
    std::optional<SnowballThrow> player_egg{};
    std::optional<SnowballThrow> player_bottle{};
    std::optional<SnowballThrow> player_splash{};
    entity::Uuid throwable_mob{};
    bool splash_lingering{};
    std::optional<SnowballThrow> player_pearl{};
    std::uint8_t pearl_ticket_delay{};
    bool drowned{}, husk{}; // discriminate the shared zombie fields on restore
    std::optional<EndermitePayload> endermite{};
    std::optional<ZombiePayload> zombie{};
    std::optional<PiglinAnger> piglin{};
    std::optional<VillageRecord> infected{};
    std::optional<SkeletonPayload> skeleton{};
    contracts::SkeletonSpecies skeleton_type{};
    std::optional<FireworkRocketPayload> rocket{};
    std::optional<TridentPayload> trident{};
    std::optional<DragonRecord> dragon{};
    std::optional<CrystalPayload> crystal{};
    std::optional<LightningPayload> lightning{};
    std::optional<FishPayload> fish{};
    contracts::FishSpecies fish_type{};
    std::optional<GroundMobPayload> mob{};
    EntityKind mob_type{};
    std::optional<SpiderPayload> spider{};
    EntityKind spider_type{};
    std::optional<CreeperPayload> creeper{};
    std::optional<FishingPayload> fishing{};
    std::optional<OminousItemPayload> ominous_item{};
    std::optional<FangPayload> fangs{};
    std::optional<HangingPayload> hanging{};
    std::optional<ExhibitPayload> exhibit{};
    std::optional<EyePayload> eye{};
    std::optional<AreaCloudPayload> area_cloud{};
    std::optional<FireballPayload> fireball{};
    [[nodiscard]] std::span<const std::string> tags() const noexcept {
        if (eye) return eye->tags.values();
        if (exhibit) return exhibit->tags.values();
        if (hanging) return hanging->tags.values();
        if (fangs) return fangs->tags.values();
        if (ominous_item) return ominous_item->tags.values();
        if (fireball) return fireball->tags.values();
        if (mob) return mob->tags.values();
        if (spider) return spider->tags.values();
        if (creeper) return creeper->tags.values();
        return fish ? fish->tags.values() : projectile_tags.values();
    }
    CartRecord cart{};
    BoatFittings hull{};
    BoatRide ride{};
    bool operator==(const EntityFields&) const = default;
};

// Each stable kind owns its slot, including the four kinds that
// share a timer schema. Retagging a payload cannot change its species.
struct EntityPayloads : contracts::Alternatives<
    ItemPayload, FallingPayload, TntPayload, ArrowPayload, SnowballPayload, MinecartPayload,
    BoatPayload, OrbPayload, AnimalPayload, AnimalPayload, AnimalPayload, AnimalPayload, EggPayload,
    ExperienceBottlePayload, EnderPearlPayload, EndermitePayload, SplashPayload, ZombiePayload, FireworkRocketPayload,
    DrownedPayload, TridentPayload, SkeletonPayload, StrayPayload, BoggedPayload, LightningPayload, ZombifiedPiglinPayload,
    FishPayload, FishPayload, FishPayload, FishPayload, CreeperPayload, AreaCloudPayload,
    FishingPayload, SpiderPayload, SpiderPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, HuskPayload, WitherSkeletonPayload, GroundMobPayload, CrystalPayload,
    GroundMobPayload, DragonRecord, FireballPayload, FireballPayload, FireballPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload, GroundMobPayload, GroundMobPayload, ZombieVillagerPayload,
    OminousItemPayload, GroundMobPayload, FireballPayload, FireballPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload, FireballPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload, FangPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    FireballPayload, FireballPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    GroundMobPayload, GroundMobPayload, GroundMobPayload,
    HangingPayload, HangingPayload, HangingPayload,
    ExhibitPayload, ExhibitPayload, ExhibitPayload, ExhibitPayload, ExhibitPayload,
    GroundMobPayload, GroundMobPayload, EyePayload> {};

struct Entity : EntityHeader {
    Entity() = default;
    explicit Entity(EntityKind k) { set_kind(k); }
    // Defined in one file. The payload has over a hundred alternatives, and
    // copying it inline doubled every object file that handles an entity.
    Entity(const Entity&);
    Entity(Entity&&) noexcept;
    Entity& operator=(const Entity&);
    Entity& operator=(Entity&&) noexcept;
    ~Entity();
    [[nodiscard]] bool fish_family() const noexcept { return fish_species(kind) != contracts::FishSpecies::none; }
    FishPayload& fish();
    const FishPayload& fish() const;
    FishingPayload& fishing() { return contracts::get<FishingPayload>(payload_); }
    const FishingPayload& fishing() const { return contracts::get<FishingPayload>(payload_); }
    [[nodiscard]] bool fireball_family() const noexcept {
        return kind == EntityKind::dragon_fireball || kind == EntityKind::small_fireball || kind == EntityKind::fireball;
    }
    [[nodiscard]] bool wind_charge() const noexcept {
        return kind == EntityKind::wind_charge || kind == EntityKind::breeze_wind_charge;
    }
    // These projectiles share direction, owner identity and launch history.
    // Wind charges carry no items and never apply fireball burn logic.
    [[nodiscard]] bool directional_projectile() const noexcept {
        return fireball_family() || wind_charge() || kind == EntityKind::llama_spit ||
               kind == EntityKind::wither_skull || kind == EntityKind::shulker_bullet;
    }
    FireballPayload& fireball();
    const FireballPayload& fireball() const;
    [[nodiscard]] bool hanging() const noexcept { return hanging_kind(kind); }
    [[nodiscard]] bool exhibition() const noexcept { return exhibit_kind(kind); }
    ExhibitPayload& exhibit();
    const ExhibitPayload& exhibit() const;
    HangingPayload& wall();
    const HangingPayload& wall() const;
    FangPayload& fangs() { return contracts::get<FangPayload>(payload_); }
    const FangPayload& fangs() const { return contracts::get<FangPayload>(payload_); }
    OminousItemPayload& ominous_item() { return contracts::get<OminousItemPayload>(payload_); }
    EyePayload& eye() { return contracts::get<EyePayload>(payload_); }
    const OminousItemPayload& ominous_item() const { return contracts::get<OminousItemPayload>(payload_); }
    const EyePayload& eye() const { return contracts::get<EyePayload>(payload_); }
    AreaCloudPayload& area_cloud() { return contracts::get<AreaCloudPayload>(payload_); }
    const AreaCloudPayload& area_cloud() const { return contracts::get<AreaCloudPayload>(payload_); }
    [[nodiscard]] bool slime_family() const noexcept {
        return kind == EntityKind::slime || kind == EntityKind::magma_cube;
    }
    [[nodiscard]] bool fire_mob() const noexcept {
        return kind == EntityKind::blaze || kind == EntityKind::ghast;
    }
    [[nodiscard]] bool uses_mob_payload() const noexcept {
        return kind == EntityKind::silverfish || kind == EntityKind::iron_golem ||
               kind == EntityKind::enderman || kind == EntityKind::warden || slime_family() || fire_mob() ||
               kind == EntityKind::villager || kind == EntityKind::witch || kind == EntityKind::cat ||
               kind == EntityKind::breeze || equipped_kind(kind);
    }
    GroundMobPayload& mob();
    const GroundMobPayload& mob() const;
    [[nodiscard]] EntityId jockey() const {
        return kind == EntityKind::skeleton_horse || kind == EntityKind::ravager ? mob().equipped().jockey : EntityId{};
    }
    [[nodiscard]] bool spider_family() const noexcept {
        return kind == EntityKind::spider || kind == EntityKind::cave_spider;
    }
    SpiderPayload& spider();
    const SpiderPayload& spider() const;
    CreeperPayload& creeper() { return contracts::get<CreeperPayload>(payload_); }
    const CreeperPayload& creeper() const { return contracts::get<CreeperPayload>(payload_); }
    [[nodiscard]] bool spider_or_creeper() const noexcept {
        return spider_family() || kind == EntityKind::creeper;
    }
    [[nodiscard]] bool waypoint_source() const noexcept {
        return animal_species(kind) || fish_family() || undead_family() || has_ground_body() ||
               kind == EntityKind::ender_dragon;
    }
    [[nodiscard]] bool supports_locator(const contracts::VersionBundle& bundle) const noexcept {
        const auto& value = locator.read();
        return !value.active() || (bundle.protocol == 772 && bundle.rules && bundle.rules->id == contracts::portal_rules &&
                                   waypoint_source() && value.valid(false));
    }
    [[nodiscard]] bool has_ground_body() const noexcept {
        return spider_or_creeper() || uses_mob_payload();
    }
    HostileMobPayload& hostile_mob() {
        if (uses_mob_payload()) return mob();
        if (spider_family()) return spider();
        return creeper();
    }
    const HostileMobPayload& hostile_mob() const {
        if (uses_mob_payload()) return mob();
        if (spider_family()) return spider();
        return creeper();
    }
    [[nodiscard]] bool zombie_family() const noexcept {
        return kind == EntityKind::zombie || kind == EntityKind::husk ||
               kind == EntityKind::zombie_villager || kind == EntityKind::drowned || kind == EntityKind::zombified_piglin;
    }
    [[nodiscard]] bool skeleton_family() const noexcept {
        return skeleton_species(kind) != contracts::SkeletonSpecies::none;
    }
    [[nodiscard]] bool undead_family() const noexcept { return zombie_family() || skeleton_family(); }
    // The undead tag also covers species with a ground actor payload.
    [[nodiscard]] bool undead_effects() const noexcept {
        return undead_family() || undead_horse(kind) || kind == EntityKind::zoglin ||
               kind == EntityKind::wither || kind == EntityKind::phantom;
    }
    [[nodiscard]] bool ground_hunter() const noexcept {
        return undead_family() || has_ground_body() || kind == EntityKind::endermite;
    }
    [[nodiscard]] std::optional<GroundRoam> ground_roam() const noexcept;
    // Whether its kind and its own data let it break doors.
    [[nodiscard]] bool breaks_doors() const noexcept;
    [[nodiscard]] bool set_ground_roam(std::optional<GroundRoam>);
    // Seed each living or weather entity before publishing its first appearance.
    // Returning entities keep their stored stream across id changes.
    void assign_spawn_id(EntityId assigned) noexcept {
        id = assigned;
        if ((animal_species(kind) || undead_family() || fish_family() || has_ground_body() ||
             kind == EntityKind::lightning_bolt || kind == EntityKind::end_crystal ||
             kind == EntityKind::ender_dragon || kind == EntityKind::ominous_item_spawner || kind == EntityKind::evoker_fangs || hanging_kind(kind) || exhibit_kind(kind) || kind == EntityKind::eye_of_ender ||
             kind == EntityKind::firework_rocket || kind == EntityKind::trident || kind == EntityKind::ender_pearl ||
             kind == EntityKind::splash || kind == EntityKind::experience_bottle || kind == EntityKind::egg ||
             directional_projectile()) && !seeded) {
            own_random = animal::birth_random(id);
            seeded = true;
        }
    }
    void set_kind(EntityKind); // start with that kind's defaults, keeping the common header
    [[nodiscard]] const Leash* leash() const noexcept;
    [[nodiscard]] bool set_leash(std::optional<Leash>);
    // The attributes that only this living creature has. Most have none.
    [[nodiscard]] const contracts::SavedAttributes& saved_attributes() const noexcept;
    [[nodiscard]] bool set_saved_attributes(contracts::SavedAttributes);
    [[nodiscard]] bool living_body() const noexcept {
        return animal_species(kind) || kind == EntityKind::endermite || undead_family() || fish_family() || has_ground_body();
    }
    // The value of an attribute: the base of the kind, which a saved base
    // replaces, the terms that the payload adds and the saved modifiers.
    [[nodiscard]] double attribute(contracts::AttributeKey key, double own,
                                   std::initializer_list<contracts::AttributeTerm> terms = {}) const noexcept {
        const auto& saved = saved_attributes();
        return saved.empty() || !saved.find(key) ? contracts::combine_attribute(own, terms) : saved.value(key, own, terms);
    }
    // The health that the kind, or a payload with a size or a pedigree, can
    // have, and the same with the saved attribute.
    [[nodiscard]] float own_health() const noexcept;
    [[nodiscard]] float maximum_health() const noexcept;
    // The health of livestock above the limit of its kind, otherwise zero.
    [[nodiscard]] float raised_health() const noexcept;
    [[nodiscard]] bool valid_raised_health(float hp) const noexcept;
    bool set_raised_health(float hp);
    [[nodiscard]] bool supports_leash(const contracts::VersionBundle& bundle,
                                      const contracts::WorldShape& shape) const noexcept {
        const auto* data = leash();
        if (!data) return true;
        return bundle.rules && bundle.rules->id == contracts::portal_rules && leash_body() && data->valid() &&
               uuid != entity::Uuid{} && data->holder != uuid &&
               (!data->home || (bundle.protocol == 772 && kind != EntityKind::boat)) &&
               (!data->fence || shape.contains_position_y(data->fence->y));
    }
    [[nodiscard]] bool quad_leash_body() const noexcept {
        if (kind == EntityKind::boat) return true;
        return (kind == EntityKind::camel || (equine(kind) && !llama_kind(kind))) &&
               !mob().equipped().profile.young();
    }
    [[nodiscard]] bool leash_body() const noexcept {
        return kind == EntityKind::boat || animal_species(kind) || kind == EntityKind::endermite ||
               undead_family() || fish_family() || (has_ground_body() && kind != EntityKind::armor_stand);
    }
    // The command tags of any kind of entity, wherever they are kept.
    [[nodiscard]] const EntityTags& tags() const noexcept;
    [[nodiscard]] bool set_tags(EntityTags);
    [[nodiscard]] bool own_tag_slot() const noexcept;
    // The same list, except that kinds with a list in their payload other
    // than the projectile section read as untagged.
    [[nodiscard]] const EntityTags& projectile_tags() const noexcept;
    [[nodiscard]] bool set_projectile_tags(EntityTags);
    // After a tipped arrow fades, the actor can retain its custom data
    // independently of the ordinary arrow available for pickup.
    [[nodiscard]] const contracts::ComponentPatch& arrow_data() const noexcept;
    [[nodiscard]] bool set_arrow_data(contracts::ComponentPatch);
    // A mob shot or explicit summon can carry its own base damage.
    // Leave the common 2.0 value out of the shared entity allocation.
    [[nodiscard]] double arrow_damage() const noexcept;
    [[nodiscard]] bool set_arrow_damage(double);
    void fade_arrow();
    ItemPayload& item() { return contracts::get<ItemPayload>(payload_); }
    const ItemPayload& item() const { return contracts::get<ItemPayload>(payload_); }
    OrbPayload& orb() { return contracts::get<OrbPayload>(payload_); }
    const OrbPayload& orb() const { return contracts::get<OrbPayload>(payload_); }
    FallingPayload& falling() { return contracts::get<FallingPayload>(payload_); }
    const FallingPayload& falling() const { return contracts::get<FallingPayload>(payload_); }
    TntPayload& tnt() { return contracts::get<TntPayload>(payload_); }
    const TntPayload& tnt() const { return contracts::get<TntPayload>(payload_); }
    ArrowPayload& arrow() { return contracts::get<ArrowPayload>(payload_); }
    const ArrowPayload& arrow() const { return contracts::get<ArrowPayload>(payload_); }
    SnowballPayload& snowball() { return contracts::get<SnowballPayload>(payload_); }
    const SnowballPayload& snowball() const { return contracts::get<SnowballPayload>(payload_); }
    [[nodiscard]] entity::Uuid throwable_caster() const noexcept {
        if (kind == EntityKind::snowball) return snowball().caster;
        return kind == EntityKind::splash ? splash().mob_owner() : entity::Uuid{};
    }
    EggPayload& egg() { return contracts::get<EggPayload>(payload_); }
    const EggPayload& egg() const { return contracts::get<EggPayload>(payload_); }
    ExperienceBottlePayload& experience_bottle() { return contracts::get<ExperienceBottlePayload>(payload_); }
    const ExperienceBottlePayload& experience_bottle() const { return contracts::get<ExperienceBottlePayload>(payload_); }
    SplashPayload& splash() { return contracts::get<SplashPayload>(payload_); }
    const SplashPayload& splash() const { return contracts::get<SplashPayload>(payload_); }
    EnderPearlPayload& ender_pearl() { return contracts::get<EnderPearlPayload>(payload_); }
    const EnderPearlPayload& ender_pearl() const { return contracts::get<EnderPearlPayload>(payload_); }
    EndermitePayload& endermite() { return contracts::get<EndermitePayload>(payload_); }
    const EndermitePayload& endermite() const { return contracts::get<EndermitePayload>(payload_); }
    SkeletonPayload& skeleton() {
        if (kind == EntityKind::stray) return contracts::get<StrayPayload>(payload_);
        if (kind == EntityKind::bogged) return contracts::get<BoggedPayload>(payload_);
        if (kind == EntityKind::wither_skeleton) return contracts::get<WitherSkeletonPayload>(payload_);
        return contracts::get<SkeletonPayload>(payload_);
    }
    const SkeletonPayload& skeleton() const {
        if (kind == EntityKind::stray) return contracts::get<StrayPayload>(payload_);
        if (kind == EntityKind::bogged) return contracts::get<BoggedPayload>(payload_);
        if (kind == EntityKind::wither_skeleton) return contracts::get<WitherSkeletonPayload>(payload_);
        return contracts::get<SkeletonPayload>(payload_);
    }
    UndeadPayload& undead() {
        if (skeleton_family()) return skeleton();
        return zombie();
    }
    const UndeadPayload& undead() const {
        if (skeleton_family()) return skeleton();
        return zombie();
    }
    DrownedPayload& drowned() { return contracts::get<DrownedPayload>(payload_); }
    const DrownedPayload& drowned() const { return contracts::get<DrownedPayload>(payload_); }
    [[nodiscard]] bool village_family() const noexcept {
        return kind == EntityKind::villager || kind == EntityKind::zombie_villager;
    }
    [[nodiscard]] bool merchant_actor() const noexcept {
        return kind == EntityKind::villager || kind == EntityKind::wandering_trader;
    }
    const VillageState& resident() const {
        if (kind == EntityKind::wandering_trader) return mob().equipped().market.read();
        if (kind == EntityKind::villager) return mob().villager();
        return contracts::get<ZombieVillagerPayload>(payload_).resident.read();
    }
    VillageState& edit_resident() {
        if (kind == EntityKind::wandering_trader) return mob().edit_equipped().market.edit();
        if (kind == EntityKind::villager) return mob().edit_villager();
        return contracts::get<ZombieVillagerPayload>(payload_).resident.edit();
    }
    PiglinAnger& piglin() { return contracts::get<ZombifiedPiglinPayload>(payload_).anger; }
    const PiglinAnger& piglin() const { return contracts::get<ZombifiedPiglinPayload>(payload_).anger; }
    ZombiePayload& zombie() {
        if (kind == EntityKind::zombie_villager) return contracts::get<ZombieVillagerPayload>(payload_);
        if (kind == EntityKind::zombified_piglin) return contracts::get<ZombifiedPiglinPayload>(payload_);
        if (kind == EntityKind::husk) return contracts::get<HuskPayload>(payload_);
        return kind == EntityKind::drowned ? drowned() : contracts::get<ZombiePayload>(payload_);
    }
    const ZombiePayload& zombie() const {
        if (kind == EntityKind::zombie_villager) return contracts::get<ZombieVillagerPayload>(payload_);
        if (kind == EntityKind::zombified_piglin) return contracts::get<ZombifiedPiglinPayload>(payload_);
        if (kind == EntityKind::husk) return contracts::get<HuskPayload>(payload_);
        return kind == EntityKind::drowned ? drowned() : contracts::get<ZombiePayload>(payload_);
    }
    DragonState& dragon() { return contracts::get<DragonRecord>(payload_).edit(); }
    const DragonState& dragon() const { return contracts::get<DragonRecord>(payload_).read(); }
    CrystalPayload& crystal() { return contracts::get<CrystalPayload>(payload_); }
    const CrystalPayload& crystal() const { return contracts::get<CrystalPayload>(payload_); }
    LightningPayload& lightning() { return contracts::get<LightningPayload>(payload_); }
    const LightningPayload& lightning() const { return contracts::get<LightningPayload>(payload_); }
    TridentPayload& trident() { return contracts::get<TridentPayload>(payload_); }
    const TridentPayload& trident() const { return contracts::get<TridentPayload>(payload_); }
    FireworkRocketPayload& rocket() { return contracts::get<FireworkRocketPayload>(payload_); }
    const FireworkRocketPayload& rocket() const { return contracts::get<FireworkRocketPayload>(payload_); }
    [[nodiscard]] bool is_vehicle() const noexcept {
        return kind == EntityKind::boat || kind == EntityKind::minecart;
    }
    ActorState<BoatRide>& vehicle_ride() { return kind == EntityKind::boat ? boat().ride : minecart().ride; }
    const ActorState<BoatRide>& vehicle_ride() const { return kind == EntityKind::boat ? boat().ride : minecart().ride; }
    // Only call these on boats and minecarts. Both use the same immutable
    // cargo snapshot and publish a replacement at commit time.
    CartRecord& vehicle_load() { return kind == EntityKind::boat ? boat().load : minecart().load; }
    const CartRecord& vehicle_load() const { return kind == EntityKind::boat ? boat().load : minecart().load; }
    MinecartPayload& minecart() { return contracts::get<MinecartPayload>(payload_); }
    const MinecartPayload& minecart() const { return contracts::get<MinecartPayload>(payload_); }
    BoatPayload& boat() { return contracts::get<BoatPayload>(payload_); }
    const BoatPayload& boat() const { return contracts::get<BoatPayload>(payload_); }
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
    // Thrower is a source reference to a player or another entity. It
    // survives the source leaving the level and grants no pickup rights.
    [[nodiscard]] std::optional<entity::Uuid> item_thrower() const noexcept;
    [[nodiscard]] bool set_item_thrower(std::optional<entity::Uuid>);

    std::int32_t& health() { return kind == EntityKind::item ? item().health : orb().health; }
    [[nodiscard]] bool matches_kind() const noexcept { return payload_.index() + 1 == static_cast<unsigned>(kind); }
    // A command validates the proposed body before it has an identity.
    // assign_spawn_id installs its random stream at insertion.
    [[nodiscard]] bool may_spawn_ground(std::string_view rules) const noexcept {
        return rules == contracts::portal_rules && has_ground_body() && matches_kind();
    }
    // An animal that boats, slime blocks or pistons moved, since v15.
    [[nodiscard]] bool pushed_animal() const noexcept {
        return matches_kind() && animal_species(kind) &&
               (velocity != contracts::Vec3{} || fall_distance || piston_push != contracts::Vec3{});
    }
    // Unversioned consumers, including Anvil export, only handle the original kinds.
    [[nodiscard]] bool has_active_kind(std::string_view rules = {}) const noexcept {
        if (in_transit() && (rules != contracts::portal_rules || !valid_transit())) return false;
        if (!contact.valid(frozen_ticks)) return false;
        if ((air != damage::max_air || frozen_ticks || contact.present()) && (rules != contracts::portal_rules ||
            (!animal_species(kind) && kind != EntityKind::endermite && !undead_family() && !fish_family() &&
             !has_ground_body()))) return false;
        if (animal_fractions().present() && rules != contracts::portal_rules) return false;
        if (rules != contracts::portal_rules && animal_attacker().present()) return false;
        if (rules != contracts::portal_rules && animal_display().present()) return false;
        if (rules != contracts::portal_rules && !saved_attributes().empty()) return false;
        if (leash() && (rules != contracts::portal_rules || !leash_body() ||
                        (uuid != entity::Uuid{} && leash()->holder == uuid))) return false;
        if (rules != contracts::portal_rules && ground_roam()) return false;
        if (kind == EntityKind::boat && matches_kind() && rules != contracts::portal_rules &&
            (boat().extended() || boat().ride.read().active())) return false;
        if (kind == EntityKind::minecart && matches_kind() && (minecart().load || minecart().ride.read().active()) &&
            rules != contracts::portal_rules)
            return false;
        if (rules != contracts::portal_rules && animal_traits().present()) return false;
        if (rules != contracts::portal_rules && animal_effect_profile().present()) return false;
        if (!animal_effects().empty() && rules != contracts::portal_rules) return false;
        if (kind == EntityKind::arrow && matches_kind() && arrow().shot && rules != contracts::portal_rules) return false;
        if (has_ground_body()) return seeded && may_spawn_ground(rules);
        if (kind == EntityKind::endermite || undead_family() || fish_family() || kind == EntityKind::firework_rocket ||
            kind == EntityKind::trident || kind == EntityKind::lightning_bolt || kind == EntityKind::end_crystal ||
            kind == EntityKind::ender_dragon ||
            kind == EntityKind::area_effect_cloud || kind == EntityKind::ominous_item_spawner || kind == EntityKind::evoker_fangs || hanging_kind(kind) || exhibit_kind(kind) || kind == EntityKind::eye_of_ender ||
            directional_projectile() || kind == EntityKind::fishing_bobber)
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
        if (rules != contracts::portal_rules && pushed_animal()) return false;
        if (kind == EntityKind::pig && rules != contracts::portal_rules) return false;
        if (kind == EntityKind::sheep && matches_kind() && (animal().sheared || animal().wool_color) &&
            rules != contracts::portal_rules)
            return false;
        if (gravity_free_item() || item_owner() || item_thrower()) return rules == contracts::portal_rules;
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
    [[nodiscard]] bool supports_enderman(const contracts::VersionBundle&) const;
    [[nodiscard]] bool supports_equipped(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_breeze(const contracts::VersionBundle& bundle) const noexcept {
        return kind != EntityKind::breeze || (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
               (bundle.protocol == 769 || (bundle.protocol == 772 && !mob().breeze().cooled)));
    }
    [[nodiscard]] bool supports_hut_resident(const contracts::VersionBundle& bundle) const noexcept {
        if (kind != EntityKind::witch && kind != EntityKind::cat) return true;
        if (!matches_kind() || !bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
        const bool cooled = kind == EntityKind::witch ? mob().witch().cooled : mob().cat().cooled;
        return bundle.protocol == 769 || (bundle.protocol == 772 && !cooled);
    }
    [[nodiscard]] bool supports_fire_mob(const contracts::VersionBundle& bundle) const noexcept {
        return !fire_mob() || (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
               (bundle.protocol == 769 || (bundle.protocol == 772 && !mob().airborne().cooled)));
    }
    [[nodiscard]] bool supports_endermite(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_fish(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_village(const contracts::VersionBundle& bundle) const noexcept {
        return !village_family() || (matches_kind() && bundle.rules && bundle.rules->id == contracts::portal_rules &&
                                    resident().compatible(bundle.protocol));
    }
    [[nodiscard]] bool supports_zombie(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_skeleton(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_cart(const contracts::VersionBundle&) const;
    [[nodiscard]] bool supports_fireball(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_ominous_item(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_eye(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_hanging(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_exhibit(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_rocket(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_trident(const contracts::VersionBundle&) const noexcept;
    // A vertical flight with an unsigned Flight value can pass the
    // ordinary restoration limit. Bound any excess by time already flown.
    [[nodiscard]] double rocket_ascent() const noexcept {
        if (kind != EntityKind::firework_rocket || !matches_kind()) return 0;
        const auto life = rocket().life;
        return life > 0 && life <= 2571 ? max_entity_speed * life : 0;
    }
    [[nodiscard]] bool supports_snowball(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_pearl(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_splash(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_crossbow(const contracts::VersionBundle&, std::uint64_t next_id) const noexcept;
    [[nodiscard]] bool supports_bottle(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_egg(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool supports_animal_variant(const contracts::VersionBundle& bundle) const noexcept {
        if (!animal_species(kind)) return true;
        if (!matches_kind() || !animal().valid_variant(kind)) return false;
        const auto& ride = animal().pig.read();
        if (ride.active() && (kind != EntityKind::pig || !ride.valid() || !bundle.rules ||
            bundle.rules->id != contracts::portal_rules ||
            (bundle.protocol == 769 && (!ride.saddle.components.empty() || ride.drop != 0.f)) ||
            (!ride.saddle.components.empty() && ride.saddle.components.protocol() != bundle.protocol))) return false;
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
    contracts::OneOf<EntityPayloads> payload_;
    void install_animal_extra(AnimalFractions, std::vector<effects::Effect>, AnimalAttacker, AnimalEffectProfile,
                              AnimalTraits, const AnimalName&, std::optional<GroundRoam>);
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
// Before v15 carts could push each other past max_entity_speed, and such a
// world has to open. A cart's own step is capped along both horizontal axes
// before it moves, so that no sweep depends on this speed; the bound keeps its
// square finite. Everything else needs valid_velocity.
[[nodiscard]] bool shoved_cart(const Entity& e, const contracts::VersionBundle& bundle) noexcept;
// The boats both target versions have, by BoatPayload::variant.
using contracts::boat_types;
using contracts::chest_boat_types;
[[nodiscard]] constexpr std::string_view boat_name(const BoatPayload& b) noexcept {
    return b.variant >= boat_types.size() ? std::string_view{} : (b.chest() ? chest_boat_types : boat_types)[b.variant];
}
// What a spawn or load record says about the entity: an item's stack
// (packed), a falling block's state (raw), primed TNT's fuse, an experience
// orb's experience (low 32 bits) and orbs (high 32 bits).
[[nodiscard]] inline std::uint64_t entity_payload(const Entity& e) {
    switch (e.kind) {
    case EntityKind::falling_block: return e.falling().carried.raw();
    case EntityKind::primed_tnt: return static_cast<std::uint32_t>(e.tnt().fuse);
    case EntityKind::boat: return e.boat().variant + (e.boat().chest() ? boat_types.size() : 0);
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

// Payment stays in the player's custody. The result is derived from the
// current quotation and can never be recovered as an independent stack.
struct MerchantSession {
    EntityId target{};
    std::uint8_t offer{};
    // The menu fixes its discounts at open, even when a completed
    // purchase changes this customer's gossip while it remains open.
    std::int32_t standing{};
    std::uint16_t hero{}; // effect level at menu open, zero when absent
    std::array<ItemStack, 2> payment{};
    [[nodiscard]] bool open() const noexcept { return target.value != 0; }
    bool operator==(const MerchantSession&) const = default;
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
    contracts::Knowledge knowledge{};
    contracts::Statistics statistics{};
    ActorState<MerchantSession> merchant{};
    [[nodiscard]] bool valid_merchant(const contracts::VersionBundle&) const noexcept;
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
    // A disconnected player's RootVehicle. The first record is the boat,
    // followed by its optional creature passenger. Neither has a world turn.
    std::vector<Entity> saved_boat;
    // Shoulder pets retain their UUIDs while absent from the level. IDs are
    // private one-based positions in this pair, independent of the side mask.
    std::vector<Entity> shoulders;
    std::uint8_t shoulder_mask{}, shoulder_delay{};
    bool shoulder_release{};
    [[nodiscard]] bool valid_shoulders() const noexcept;
    [[nodiscard]] const Entity* on_shoulder(bool right) const noexcept {
        if (!(shoulder_mask & (right ? 2 : 1))) return nullptr;
        const unsigned index = right && (shoulder_mask & 1);
        return index < shoulders.size() ? &shoulders[index] : nullptr;
    }
    // Protocol 772 retains these pieces outside the player's inventory menu.
    std::array<ItemStack, contracts::extra_equipment_slots> extra_equipment{};
    [[nodiscard]] bool has_extra_equipment() const noexcept {
        return std::ranges::any_of(extra_equipment, [](const auto& stack) { return !stack.empty(); });
    }
    PlayerProfile profile{};
    [[nodiscard]] bool valid_profile() const noexcept;
    [[nodiscard]] bool valid_extra_equipment(const contracts::VersionBundle&) const noexcept;
    [[nodiscard]] bool empty() const noexcept {
        const auto none = [](const ItemStack& s) { return s.empty(); };
        return !avatar && profile.empty() && shoulders.empty() && pearls.empty() && !has_extra_equipment() && cursor.empty() && drag_stage == 0 && std::ranges::all_of(slots, none) && std::ranges::all_of(table, none) && table_recipe == -1
            && std::ranges::all_of(cutter, none) && cutter_recipe == -1 && std::ranges::all_of(smith, none)
            && std::ranges::all_of(grind, none) && std::ranges::all_of(loom, none) && loom_pattern == -1
            && std::ranges::all_of(anvil, none) && anvil_name.empty() && anvil_cost == 0 && std::ranges::all_of(enchant, none)
            && enchant_costs == std::array<std::int32_t, 3>{} && enchant_clues == std::array<std::int32_t, 3>{-1, -1, -1}
            && enchant_clue_levels == std::array<std::int32_t, 3>{-1, -1, -1} && xp_seed == 0 && !viewing && std::ranges::all_of(ender, none) && std::ranges::all_of(cartography, none) && std::ranges::all_of(beacon, none) && known_crafting.empty() && knowledge.empty() && statistics.empty() && merchant.read() == MerchantSession{} && xp_level == 0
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
    // Relative insertion order in the current 16x16x16 section. Zero
    // ranks tie by player key for levels saved without section order.
    std::uint64_t arrival{};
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

// Validate commands, recovery and Anvil values against the same active
// rules. The ordinary selection never exposes an experimental rule.
constexpr bool game_rule_enabled(const contracts::GameRule& rule, bool minecarts) noexcept {
    return !rule.experimental || (minecarts && rule.name == "minecartMaxSpeed");
}
contracts::Result<void> check_game_rule(const contracts::VersionBundle& bundle, const contracts::SetGameRule& rule,
                                      bool minecarts = false);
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
        ColumnStructures structures{};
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
    PendingStructures pending_structures{};
    bool operator==(const LevelDump&) const = default;
    [[nodiscard]] bool pending_hoppers_have_blocks() const;
    // Detached columns have no level-wide block entity counter. During
    // streaming saves, the caller checks the hosts in borrowed sections.
    [[nodiscard]] bool valid_spawners(bool detached, bool borrowed) const;
    [[nodiscard]] bool valid_bound_inventories(bool detached, bool borrowed) const;
};

// The level records a delay in ticks, sampled once per minute.
// Native storage also retains the remainder of the current minute.
struct TraderSchedule {
    std::int32_t delay{24000};
    std::uint8_t chance{25};
    std::uint16_t interval{1200};
    entity::Uuid last{};
    [[nodiscard]] bool valid() const noexcept {
        return delay >= 0 && chance <= 100 && interval && interval <= 1200;
    }
    bool operator==(const TraderSchedule&) const = default;
};

// The zombie siege of an overworld night. Decided at midnight, it begins as
// soon as a player is in a village. One that began keeps the night closed
// to another until daylight.
struct SiegeState {
    static constexpr std::uint8_t attempts = 20, spacing = 2;
    BlockPos spot{};      // around which its zombies appear
    std::uint8_t left{};  // attempts to come
    std::uint8_t delay{}; // ticks before the next one
    enum class Stage : std::uint8_t { none, decided, begun } stage{};
    [[nodiscard]] bool valid() const noexcept {
        if (stage > Stage::begun || left > attempts || delay > spacing || !contracts::within_border(spot) || spot.y < -4096 || spot.y >= 4096) return false;
        return left ? stage == Stage::begun : !delay && spot == BlockPos{};
    }
    bool operator==(const SiegeState&) const = default;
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
    // How dark the last tick made the sky, if the day time, the weather and
    // the rules do not say so: a block or function changed them after that.
    std::optional<std::uint8_t> darkness{};
    // The world's difficulty (contracts::SetDifficulty), peaceful until set.
    std::uint8_t difficulty{};
    bool difficulty_locked{}; // contracts::DifficultyLock
    // A journalled host option. Never inferred from imported block data.
    bool command_blocks{};
    bool forced_modes{};
    contracts::HostRules host_rules{};
    std::optional<contracts::SetWorldSpawn> world_spawn{};
    contracts::WorldBorder border{};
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
    // The structures this world saved or read from its files.
    contracts::editor::TemplateLibrary templates{};
    // Unset in histories that have never selected a default. Personal modes
    // stay with the player and are not derived from this field on restore.
    std::optional<std::uint8_t> default_game_mode{};
    // A creation-time choice in v15. Older histories never request
    // monster attempts and consume no random draws on their behalf.
    bool spawn_monsters{};
    TraderSchedule traders{};
    FunctionSchedule schedule{};
    std::uint16_t insomnia_delay{};
    std::uint16_t patrol_delay{};
    SiegeState siege{};
    RaidState raids{};
    // The water population has its own cap and is also active in
    // peaceful worlds. An unmarked recovery preserves earlier draws.
    bool spawn_water_ambient{};
    std::optional<EndFight> end_fight{};
    bool operator==(const WorldDump&) const = default;
    // Also detect incomplete snapshots at boundaries that cannot keep UUIDs.
    [[nodiscard]] bool has_entity_identity() const;
    [[nodiscard]] bool has_saved_pearls() const;
    [[nodiscard]] bool valid_saved_pearls(const contracts::VersionBundle&) const;
    // A level's state; an empty one when the level has no column.
    [[nodiscard]] const LevelDump& level(contracts::DimensionId dimension) const&;
    // The level's entry, added in order when absent.
    LevelDump& level(contracts::DimensionId dimension) &;
    [[nodiscard]] const LevelDump& overworld() const& { return level(contracts::DimensionId::overworld); }
    // A level of a temporary dump is a value: `for (auto& e : dump().overworld().entities)`
    // would otherwise walk a dump that is already gone.
    [[nodiscard]] LevelDump level(contracts::DimensionId dimension) && { return std::move(level(dimension)); }
    [[nodiscard]] LevelDump overworld() && { return std::move(*this).level(contracts::DimensionId::overworld); }
};
// Sorts the order-insensitive sections into canonical order.
void canonicalize(WorldDump& dump);
// Human-readable description of the first difference; empty when equal.
std::string first_difference(const WorldDump& a, const WorldDump& b);
// Order-sensitive 64-bit digest of a canonical dump, for compact reporting.
// Equal digests are not proof of equal states; compare dumps for evidence.
std::uint64_t digest(const WorldDump& dump);

} // namespace circuit::gameplay

extern template class circuit::contracts::OneOf<circuit::gameplay::EntityPayloads>; // entity_payloads.cpp
