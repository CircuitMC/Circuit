// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/waypoint.hpp>
#include <circuit/contracts/boat.hpp>
#include <circuit/contracts/border.hpp>
#include <circuit/contracts/hanging.hpp>
#include <circuit/contracts/exhibit.hpp>
#include <circuit/contracts/villager.hpp>
#include <circuit/contracts/cat.hpp>
#include <circuit/contracts/equipped.hpp>
#include <circuit/contracts/spawner_plan.hpp>
#include <circuit/contracts/trial.hpp>
#include <circuit/contracts/excavation.hpp>
#include <circuit/contracts/apiary.hpp>
#include <circuit/contracts/heart.hpp>
#include <circuit/contracts/command_block.hpp>
#include <circuit/contracts/mob_types.hpp>
#include <circuit/contracts/cart_device.hpp>
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/errors.hpp>
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/score.hpp>
#include <circuit/contracts/slot_read.hpp>
#include <circuit/contracts/text.hpp>
#include <circuit/contracts/stored_placement.hpp>
#include <circuit/contracts/bossbar.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/contracts/structure_record.hpp>
#include <circuit/contracts/knowledge.hpp>
#include <circuit/contracts/one_of.hpp>
#include <circuit/contracts/projectile.hpp>
#include <circuit/contracts/skeleton.hpp>
#include <circuit/contracts/fish.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Normalized external intents. Network, plugin and test code submit these
// values; the simulation validates them under the selected rules. A command
// never carries a pointer into world storage.
namespace circuit::contracts {

struct SetBlock {
    BlockPos pos;
    std::uint32_t state{}; // Encoded by the selected rule set's block registry.
    std::optional<Generation> expected_generation; // Rejects a write prepared for an older chunk lifetime.
    // Operator command placement has its own history tag. Ordinary
    // direct writes keep the original behavior and byte representation.
    bool command_placement{};
    // Only tag 81 carries a configured cage. Raw tag 0 and operator
    // tag 62 do not enable block entity behavior on their own.
    std::optional<PassiveSpawner> spawner{};
    CommandRecord program{};
    trial::Record trial{}; // tags 176 and 177, operator placement only
    Brushable treasure{}; // Extended tag 255, no active excavation.
    apiary::Record hive{}; // Extended tag 292, or 324 when a bee has a name or effects.
    HeartRecord heart{}; // Extended tag 297.
    cage_plan::Record plan{}; // Extended tag 305, only with a spawner.
    editor::Record editor{}; // Extended tag 308.
    bool operator==(const SetBlock&) const = default;
};
// Interaction with a block, as a player's use: toggles a lever, cycles a
// repeater's delay, toggles a comparator's mode.
struct UseBlock {
    BlockPos pos;
    bool operator==(const UseBlock&) const = default;
};
// A successful inventory inspection opens the sealed chest it read.
// Carry only its private seed. No proposed slots can overwrite an edit.
struct ResolveLoot {
    BlockPos pos{};
    std::int64_t expected_seed{};
    bool operator==(const ResolveLoot&) const = default;
};

struct InsertItem {
    BlockPos pos;
    std::uint8_t slot{};
    ItemStack stack;
    // Tag 89 assigns the slot, including an empty stack. Tag 2 still adds.
    bool replace{};
    // Tag 316: the player slot that an assigned stack is a copy of.
    std::optional<SlotRead> read{};
    bool operator==(const InsertItem&) const = default;
};
struct SpawnItem {
    Vec3 position;
    Vec3 velocity;
    ItemStack stack;
    std::uint16_t pickup_delay{}; // 0 to 32767 (never picked up)
    std::int32_t age{};           // -32768 (never ages) or 0 to 32767
    bool command_summon{}; // explicitly summoned ordinary stack, distinct from a direct spawn
    bool no_gravity{}; // only a command summon can explicitly disable gravity
    bool operator==(const SpawnItem&) const = default;
};
[[nodiscard]] inline bool valid_spawn_equipment(const std::vector<ItemStack>& equipment) noexcept {
    std::int32_t protocol{};
    for (const auto& stack : equipment) {
        if (stack.empty() || stack.count > max_stack_size) return false;
        if (stack.components.empty()) continue;
        const auto release = stack.components.protocol();
        if ((release != 769 && release != 772) || (protocol && protocol != release)) return false;
        protocol = release;
    }
    return true;
}
// Tag 103. A summon without NBT requests the normal spawn rolls.
// An explicit compound (including {}) selects the supplied state.
struct SpawnZombie {
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{20.f};
    std::uint16_t fire{};
    bool baby{}, no_ai{}, no_gravity{}, persistent{}, left_handed{};
    bool can_pick_up_loot{}, can_break_doors{}, natural{};
    bool drowned{}; // selects the entity type, even in the compact natural form
    bool zombified_piglin{}; // replay tag 114
    bool husk{}; // tag 144 selects exactly one of two additional undead kinds
    // Low to high: main hand, off hand, feet, legs, chest, head.
    // Each set bit consumes the next nonempty stack in equipment.
    std::uint8_t slots{};
    std::vector<ItemStack> equipment{};

    [[nodiscard]] bool valid() const noexcept {
        if (drowned + zombified_piglin + husk > 1 || !within_border(position)) return false;
        if (natural) {
            // The compact form omits these fields, including signs of zero.
            return velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
                   !std::signbit(velocity.z) && yaw == 0 && pitch == 0 && !std::signbit(yaw) &&
                   !std::signbit(pitch) && health == 20.f && !fire && !baby && !no_ai && !no_gravity &&
                   !persistent && !left_handed && !can_pick_up_loot && !can_break_doors && !slots && equipment.empty();
        }
        if (!(std::abs(velocity.x) <= 64 && std::abs(velocity.y) <= 64 && std::abs(velocity.z) <= 64 &&
              std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f && health >= 0 && health <= 20.f) ||
            std::signbit(health) || fire > 32767 || slots > 63 ||
            equipment.size() != static_cast<std::size_t>(std::popcount(slots))) return false;
        return valid_spawn_equipment(equipment);
    }
    bool operator==(const SpawnZombie&) const = default;
};

[[nodiscard]] inline bool valid_spawn_metadata(const ComponentPatch& name,
                                               const std::vector<std::string>& tags) noexcept {
    if (!valid_projectile_tags(tags)) return false;
    if (!name.empty() && ((name.protocol() != 769 && name.protocol() != 772) ||
        name.added().size() != 1 || name.added().front().type != 5 || !name.removed().empty() ||
        name.typed() != ComponentPatch::Typed{} || !name.value_bytes() || name.value_bytes() > 1U << 20))
        return false;
    return true;
}

// Tags 183/184. Explicit NBT can set a profession, even when the
// ordinarily generated zombie would have drawn one at random.
struct SpawnResident {
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{20.f};
    std::uint16_t fire{};
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{}, silent{}, glowing{}, invulnerable{};
    bool name_visible{}, can_pick_up{}, natural{}, infected{}, baby{}, random_job{}, can_break_doors{};
    ComponentPatch name{};
    std::vector<std::string> tags{};
    VillageProfile profile{};
    ResidentHistory history{};
    std::int32_t age{}, forced_age{}, curing{-1};
    PlayerKey healer{};
    std::uint8_t food{};
    bool empty_offers{};

    [[nodiscard]] bool valid() const noexcept {
        if (!within_border(position) || !profile.valid() || !history.valid(infected) || !valid_spawn_metadata(name, tags) ||
            (empty_offers && !profile.offers.empty()) || !(std::abs(velocity.x) <= 64) ||
            !(std::abs(velocity.y) <= 64) || !(std::abs(velocity.z) <= 64) || !(std::abs(yaw) <= 360.f) ||
            !(std::abs(pitch) <= 90.f) || !(health >= 0.f && health <= 20.f) || std::signbit(health) ||
            fire > 32767 || food > 127 || curing < -1 || (curing < 0 && healer != PlayerKey{})) return false;
        if (infected) {
            if (age || forced_age || food || (random_job && profile.data.job != Profession::none))
                return false;
        } else if (baby || random_job || can_break_doors || curing != -1) return false;
        if (!natural) return true;
        return velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
               !std::signbit(velocity.z) && !yaw && !pitch && !std::signbit(yaw) && !std::signbit(pitch) &&
               health == 20.f && !fire && !no_ai && !no_gravity &&
               !persistent && !left_handed && !silent && !glowing && !invulnerable && !name_visible &&
               !can_pick_up && !baby && !random_job && !can_break_doors && name.empty() && tags.empty() &&
               profile == VillageProfile{} && history.empty() && !age && !forced_age && !food && curing == -1 && !empty_offers;
    }
    bool operator==(const SpawnResident&) const = default;
};

// Tag 185 addresses the living entity, before the server chooses a
// transaction or refuses the held item. A conversion changes identity.
struct PlayerVisit {
    PlayerKey player{};
    EntityId target{};
    std::uint8_t hand{};
    bool operator==(const PlayerVisit&) const = default;
};

// Tag 186 records the server action, independent of network window and
// state counters. A stale action can never move another trader's stock.
struct PlayerMerchant {
    enum class Action : std::uint8_t { select, click, close };
    PlayerKey player{};
    EntityId target{};
    Action action{};
    std::uint8_t offer{}, button{}, mode{};
    std::int16_t slot{};

    std::int32_t bundle_index{-1};
    bool sneaking{};

    [[nodiscard]] bool extended() const noexcept { return bundle_index != -1 || sneaking; }
    [[nodiscard]] bool valid() const noexcept {
        if (player == PlayerKey{} || !target.value || target.value == UINT64_MAX) return false;
        if (action == Action::select) return offer < max_merchant_offers && !slot && !button && !mode && !extended();
        if (action == Action::close) return !offer && !slot && !button && !mode && bundle_index == -1;
        if (action != Action::click || offer || (slot != -999 && (slot < 0 || slot > 38))) return false;
        if (bundle_index != -1 && (mode || button != 1 || slot < 0 || slot == 2 ||
                                   bundle_index < 0 || bundle_index > 255)) return false;
        if (sneaking && mode != 4 && (mode != 0 || slot != -999)) return false;
        if (mode == 5) return button <= 10 && (button & 3) != 3 && ((button & 3) != 1 || slot >= 0);
        if (mode == 0) return button <= 1;
        if (slot < 0) return false;
        return ((mode == 1 || mode == 4 || mode == 6) && button <= 1) ||
               (mode == 2 && (button <= 8 || button == 40)) || (mode == 3 && button == 2);
    }
    bool operator==(const PlayerMerchant&) const = default;
};

// Replay tag 120 keeps the ordinary spawn request separate from an
// explicit compound, including an explicitly empty one.
inline constexpr std::uint8_t max_creeper_radius = 8;
struct SpawnGroundMob {
    GroundSpecies species{GroundSpecies::silverfish};
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{8.f};
    std::uint16_t fire{};
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{}, silent{};
    bool glowing{}, invulnerable{}, name_visible{}, player_created{}, natural{};
    ComponentPatch name{};
    std::vector<std::string> tags{};

    // Tag 139 only. Natural requests start from multiplier one and
    // sample a size when accepted. Explicit Health has bundle semantics.
    std::uint8_t slime_size{};
    bool was_on_ground{}, implicit_health{};

    // Tag 148 only. Carried is the canonical simulation state. The
    // simulation validates its release-specific representation as well.
    std::uint32_t carried{};
    std::uint16_t anger_time{};
    PlayerKey angry_at{};
    // Tag 150. Only an explicit summon can supply the dig memory.
    std::uint16_t warden_dig{};
    // Explicit tag 163, including power zero. Natural summons draw
    // from the usual entity defaults and carry no power byte.
    std::uint8_t ghast_power{};
    // Tag 179. Only explicit summons may override raid eligibility.
    bool can_join_raid{};
    // Tag 180. An absent owner is distinct from an all-zero UUID.
    CatProfile cat{};
    // A natural request carries the initial, unrolled profile. An explicit
    // empty compound must instead bypass random attributes and equipment.
    std::optional<EquipmentProfile> equipment{};

    [[nodiscard]] bool valid() const noexcept {
        const auto maximum = equipment ? equipment->maximum(species) : ground_max_health(species, slime_size);
        if (equipped_species(species) != equipment.has_value()) return false;
        if (equipment) {
            if (slime_size || !equipment->valid(species) ||
                (natural && *equipment != EquipmentProfile::initial(species))) return false;
            if (species == GroundSpecies::armor_stand && (persistent || left_handed || no_ai)) return false;
        } else if (coded_species(species)) return false;
        if (!cat.valid() || ((natural || species != GroundSpecies::cat) && cat != CatProfile{})) return false;
        if (can_join_raid && (natural || species != GroundSpecies::witch)) return false;
        if (ghast_power && (natural || species != GroundSpecies::ghast || ghast_power > max_creeper_radius))
            return false;
        if (warden_dig && (natural || species != GroundSpecies::warden || warden_dig > 1200)) return false;
        if ((carried || anger_time || angry_at != PlayerKey{}) &&
            (natural || species != GroundSpecies::enderman)) return false;
        if ((carried && ((carried & 255) == 255 || !(carried & 255))) ||
            (angry_at != PlayerKey{} && !anger_time)) return false;
        if (slime_species(species)) {
            if ((natural && (slime_size != 1 || was_on_ground || implicit_health)) ||
                (implicit_health && health != maximum) || !(health > 0.f)) return false;
        } else if (was_on_ground || implicit_health) return false;
        if (!maximum || !within_border(position) || (player_created && species != GroundSpecies::iron_golem))
            return false;
        if (natural) {
            return velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
                   !std::signbit(velocity.z) && yaw == 0 && pitch == 0 && !std::signbit(yaw) &&
                   !std::signbit(pitch) && health == maximum && !fire && !no_ai && !no_gravity &&
                   !persistent && !left_handed && !silent && !glowing && !invulnerable && !player_created &&
                   !name_visible && name.empty() && tags.empty();
        }
        return valid_spawn_metadata(name, tags) && std::abs(velocity.x) <= 64 && std::abs(velocity.y) <= 64 &&
               std::abs(velocity.z) <= 64 && std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f &&
               health >= 0 && health <= maximum && !std::signbit(health) && fire <= 32767;
    }
    bool operator==(const SpawnGroundMob&) const = default;
};

struct SpawnSpider {
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{16.f};
    std::uint16_t fire{};
    bool cave{}, no_ai{}, no_gravity{}, persistent{}, left_handed{}, silent{};
    bool glowing{}, invulnerable{}, name_visible{}, natural{};
    ComponentPatch name{};
    std::vector<std::string> tags{};

    [[nodiscard]] bool valid() const noexcept {
        if (!within_border(position)) return false;
        const auto maximum = cave ? 12.f : 16.f;
        if (natural) {
            return velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
                   !std::signbit(velocity.z) && yaw == 0 && pitch == 0 && !std::signbit(yaw) &&
                   !std::signbit(pitch) && health == maximum && !fire && !no_ai && !no_gravity &&
                   !persistent && !left_handed && !silent && !glowing && !invulnerable &&
                   !name_visible && name.empty() && tags.empty();
        }
        return valid_spawn_metadata(name, tags) && std::abs(velocity.x) <= 64 && std::abs(velocity.y) <= 64 &&
               std::abs(velocity.z) <= 64 && std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f &&
               health >= 0 && health <= maximum && !std::signbit(health) && fire <= 32767;
    }
    bool operator==(const SpawnSpider&) const = default;
};

struct SpawnCreeper {
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{20.f};
    std::int16_t fuse{30};
    std::uint16_t fire{};
    std::uint8_t explosion_radius{3};
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{}, silent{};
    bool glowing{}, invulnerable{}, powered{}, ignited{}, name_visible{}, natural{};
    ComponentPatch name{};
    std::vector<std::string> tags{};

    [[nodiscard]] bool valid() const noexcept {
        if (!within_border(position) || explosion_radius > max_creeper_radius) return false;
        if (natural) {
            return fuse == 30 && explosion_radius == 3 && !powered && !ignited &&
                   velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
                   !std::signbit(velocity.z) && yaw == 0 && pitch == 0 && !std::signbit(yaw) &&
                   !std::signbit(pitch) && health == 20.f && !fire && !no_ai && !no_gravity &&
                   !persistent && !left_handed && !silent && !glowing && !invulnerable &&
                   !name_visible && name.empty() && tags.empty();
        }
        return valid_spawn_metadata(name, tags) && std::abs(velocity.x) <= 64 && std::abs(velocity.y) <= 64 &&
               std::abs(velocity.z) <= 64 && std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f &&
               health >= 0 && health <= 20.f && !std::signbit(health) && fire <= 32767;
    }
    bool operator==(const SpawnCreeper&) const = default;
};

// Replay tag 121 verifies the item in the selected hand at execution.
struct PlayerIgniteCreeper {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{};
    bool operator==(const PlayerIgniteCreeper&) const = default;
};

// Replay tag 115. A compact request chooses the release's ordinary
// spawn defaults. An explicit compound never draws a new variant.
struct SpawnFish {
    FishSpecies species{};
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{3.f};
    std::int32_t variant{};
    std::uint16_t fire{};
    std::uint8_t puff{};
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{}, silent{};
    bool glowing{}, invulnerable{}, from_bucket{}, name_visible{}, natural{};
    ComponentPatch name{};
    std::vector<std::string> tags{};

    [[nodiscard]] bool valid() const noexcept {
        if (!within_border(position) || !valid_fish_form(species, variant, puff)) return false;
        if (natural) {
            return !variant && !puff && velocity == Vec3{} && !std::signbit(velocity.x) &&
                   !std::signbit(velocity.y) && !std::signbit(velocity.z) && yaw == 0 && pitch == 0 &&
                   !std::signbit(yaw) && !std::signbit(pitch) && health == 3.f && !fire && !no_ai && !no_gravity &&
                   !persistent && !left_handed && !silent && !glowing && !invulnerable && !from_bucket &&
                   !name_visible && name.empty() && tags.empty();
        }
        if (!valid_spawn_metadata(name, tags)) return false;
        return std::abs(velocity.x) <= 64 && std::abs(velocity.y) <= 64 && std::abs(velocity.z) <= 64 &&
               std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f && health >= 0 && health <= 3.f &&
               !std::signbit(health) && fire <= 32767;
    }
    bool operator==(const SpawnFish&) const = default;
};

// Tag 111. The compact form omits all fields except species and position.
// Explicit equipment follows the same six-slot order as SpawnZombie.
struct SpawnSkeleton {
    SkeletonSpecies species{SkeletonSpecies::skeleton};
    Vec3 position{}, velocity{};
    float yaw{}, pitch{}, health{20.f};
    std::uint16_t fire{};
    bool sheared{}, no_ai{}, no_gravity{}, persistent{}, left_handed{};
    bool can_pick_up_loot{}, natural{};
    std::uint8_t slots{};
    std::vector<ItemStack> equipment{};

    [[nodiscard]] bool valid() const noexcept {
        if ((!skeleton_species_valid(species) && species != SkeletonSpecies::wither_skeleton) ||
            !within_border(position)) return false;
        if (natural) {
            return velocity == Vec3{} && !std::signbit(velocity.x) && !std::signbit(velocity.y) &&
                   !std::signbit(velocity.z) && yaw == 0 && pitch == 0 && !std::signbit(yaw) &&
                   !std::signbit(pitch) && health == skeleton_max_health(species) && !fire && !sheared &&
                   !no_ai && !no_gravity && !persistent && !left_handed && !can_pick_up_loot &&
                   !slots && equipment.empty();
        }
        return (!sheared || species == SkeletonSpecies::bogged) && std::abs(velocity.x) <= 64 &&
               std::abs(velocity.y) <= 64 && std::abs(velocity.z) <= 64 && std::abs(yaw) <= 360.f &&
               std::abs(pitch) <= 90.f && health >= 0.f && health <= skeleton_max_health(species) &&
               !std::signbit(health) && fire <= 32767 && slots <= 63 &&
               equipment.size() == static_cast<std::size_t>(std::popcount(slots)) &&
               valid_spawn_equipment(equipment);
    }
    bool operator==(const SpawnSkeleton&) const = default;
};
struct CrystalSummon {
    std::optional<BlockPos> beam{};
    float yaw{}, pitch{};
    bool bottom{true}, invulnerable{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(yaw) <= 360.f &&
               std::isfinite(pitch) && std::abs(pitch) <= 90.f &&
               (!beam || (contracts::within_border(*beam) && beam->y >= -2048 && beam->y <= 2047));
    }
    bool operator==(const CrystalSummon&) const = default;
};

struct VehicleLoot {
    std::string table{};
    std::int64_t seed{};
    bool operator==(const VehicleLoot&) const = default;

    [[nodiscard]] bool valid(std::span<const ItemStack> slots) const noexcept {
        return valid_storage_id(table) && table != "minecraft:chests/spawn_bonus_chest" &&
               !slots.empty() && std::ranges::all_of(slots, [](const ItemStack& s) { return s == ItemStack{}; });
    }
};

// Tag 154 is explicit even when every slot is empty. Older records of
// these type names keep their original command validation and outcome.
struct CartSummon {
    bool disabled{};
    ComponentPatch name{};
    std::vector<ItemStack> slots{};
    std::optional<PassiveSpawner> cage{};
    CartDevice device{};
    std::optional<VehicleLoot> loot{};
    bool operator==(const CartSummon&) const = default;

    [[nodiscard]] bool valid(std::string_view type) const noexcept {
        if (!valid_spawn_metadata(name, {}) || (loot && !loot->valid(slots))) return false;
        if (const auto* cart = std::get_if<CommandCart>(&device))
            return type == "minecraft:command_block_minecart" && cart->valid() && cart->wait == 4 &&
                   !disabled && slots.empty() && !cage;
        if (const auto* drive = std::get_if<FurnaceCart>(&device))
            return type == "minecraft:furnace_minecart" && drive->valid() && !drive->burning &&
                   drive->push_y == 0. && !std::signbit(drive->push_y) &&
                   !disabled && slots.empty() && !cage;
        if (const auto* bomb = std::get_if<ExplosiveCart>(&device))
            return type == "minecraft:tnt_minecart" && bomb->valid() && !disabled && slots.empty() && !cage;
        if (type == "minecraft:spawner_minecart") {
            if (disabled || !slots.empty() || !cage) return false;
            auto copy = *cage;
            if (!copy.code()) copy.species = AnimalSpecies::pig;
            return copy.valid();
        }
        const bool hopper = type == "minecraft:hopper_minecart";
        if ((!hopper && (disabled || type != "minecraft:chest_minecart")) ||
            cage || slots.size() != (hopper ? 5U : 27U)) return false;
        auto protocol = name.protocol();
        for (const auto& item : slots) {
            if (item == ItemStack{}) continue;
            if (item.empty() || !item.count || item.count > 99) return false;
            if (item.components.empty()) continue;
            if (protocol && protocol != item.components.protocol()) return false;
            protocol = item.components.protocol();
        }
        return true;
    }
};

struct FangSummon {
    PlayerKey owner{};
    std::vector<std::string> tags{};
    std::int32_t warmup{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{}, on_ground{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(pitch) <= 90.f && valid_projectile_tags(tags);
    }
    bool operator==(const FangSummon&) const = default;
};

struct EyeSummon {
    ItemStack item{};
    std::vector<std::string> tags{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{}, on_ground{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(pitch) <= 90.f && valid_projectile_tags(tags) &&
               (item == ItemStack{} || (!item.empty() && item.count <= max_stack_size));
    }
    bool operator==(const EyeSummon&) const = default;
};

struct OminousItemSummon {
    ItemStack item{};
    std::vector<std::string> tags{};
    std::int64_t after{};
    float yaw{}, pitch{};
    bool silent{}, invulnerable{}, no_gravity{}, glowing{}, on_ground{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(pitch) <= 90.f && valid_projectile_tags(tags) &&
               (item == ItemStack{} || (!item.empty() && item.count <= max_stack_size));
    }
    bool operator==(const OminousItemSummon&) const = default;
};

struct DragonSummon {
    float yaw{}, pitch{}, health{200.f};
    std::uint8_t phase{10};
    bool invulnerable{}, no_ai{}, silent{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(yaw) && std::abs(yaw) <= 360.f && std::isfinite(pitch) && std::abs(pitch) <= 90.f &&
               health > 0 && health <= 200 && phase <= 10;
    }
    bool operator==(const DragonSummon&) const = default;
};

// An entity summoned as /summon does it: of a type the rules support
// (minecraft:tnt, minecraft:arrow, minecraft:snowball), with a velocity,
// primed TNT's fuse and the ticks it burns for.
// Tag 205 preserves the distinction between a historical plain boat
// summon and an explicit hull, even with an empty chest and no fittings.
struct BoatSummon {
    float yaw{}, pitch{};
    bool invulnerable{}, silent{}, glowing{}, no_gravity{}, name_visible{}, on_ground{};
    ComponentPatch name{};
    std::vector<ItemStack> slots{};
    std::optional<VehicleLoot> loot{};
    bool operator==(const BoatSummon&) const = default;

    [[nodiscard]] bool valid(std::string_view id) const noexcept {
        if (!std::isfinite(yaw) || !(std::abs(pitch) <= 90.f) || !valid_spawn_metadata(name, {})) return false;
        const bool chest = std::ranges::find(chest_boat_types, id) != chest_boat_types.end();
        if ((!chest && std::ranges::find(boat_types, id) == boat_types.end()) ||
            slots.size() != (chest ? 27U : 0U) || (loot && !loot->valid(slots))) return false;
        auto protocol = name.protocol();
        for (const auto& slot : slots) {
            if (slot == ItemStack{}) continue;
            if (slot.empty() || !slot.count || slot.count > 99) return false;
            if (slot.components.empty()) continue;
            if (protocol && protocol != slot.components.protocol()) return false;
            protocol = slot.components.protocol();
        }
        return true;
    }
};

struct SummonEntity {
    std::string type; // resource id, e.g. "minecraft:arrow"
    Vec3 position;
    Vec3 velocity;
    std::int32_t fuse{80};
    std::int32_t fire{};
    // An experience orb's value (-32768 or more: both official servers
    // summon orbs of a negative value; client/ench_mending), the orbs merged
    // into it (1 or more) and its age (-32768 to 32767).
    std::int32_t value{};
    std::int32_t count{1};
    std::int32_t age{};
    // Keep historical summons (23/31) separate from explicit launch records.
    std::optional<ProjectileSummon> projectile{};
    std::optional<CrystalSummon> crystal{};
    std::optional<CartSummon> cart{};
    std::optional<DragonSummon> dragon{};
    std::optional<OminousItemSummon> ominous_item{};
    std::optional<BoatSummon> boat{};
    std::optional<FangSummon> fangs{};
    std::optional<HangingSummon> hanging{};
    std::optional<ExhibitSummon> exhibit{};
    std::optional<EyeSummon> eye{};
    bool operator==(const SummonEntity&) const = default;
};
struct RemoveEntity {
    EntityId id;
    bool operator==(const RemoveEntity&) const = default;
};
// Chunk tickets, as in the target versions (minecraft.wiki "Chunk", observed
// on both official servers). A ticket gives the chunks of a square around
// its center its level; every chunk further out takes one level more per
// chunk of Chebyshev distance, and a chunk takes the lowest level of any
// ticket. A chunk's load level decides whether it is loaded and its status:
// 31 and lower entity ticking, 32 block ticking, 33 border, higher unloaded.
// Its simulation level, from the tickets that simulate (all but a player's
// loading ticket), decides what runs: at 32 and lower scheduled ticks, block
// events and block entities, at 31 and lower entities too (random ticks:
// RuleSet::random_ticks). Ticket ids are unique over all levels. Changes
// take effect at the end of the command phase.
enum class TicketType : std::uint8_t {
    forced,            // /forceload, level 31; persists; keeps its level from idling
    start,             // the spawn chunks: level 32 - spawnChunkRadius
    player_loading,    // the chunks a player's view distance loads, level 31; does not simulate
    player_simulation, // a player's simulation distance: level 31 - distance at the player's chunk; simulates
                       // the chunks other tickets load, without loading any
    post_teleport,     // after a teleport, level 32 (33 through an end portal), for 5 ticks
    portal,            // where an entity arrives through a portal, level 30, for 300 ticks
    ender_pearl,       // a thrown ender pearl's chunk, level 31, for 40 ticks while it flies
    dragon,            // the dragon fight, level 24
    unknown,           // a chunk needed for one tick, level 33
};
inline constexpr std::uint8_t ticket_type_count = 9;
inline constexpr std::uint8_t unloaded_level = 34;      // and higher: not loaded

struct AddTicket {
    std::uint32_t ticket{};
    ChunkPos center;
    std::uint8_t radius{};       // the square of chunks within this distance takes the level
    TicketType type{};
    std::uint8_t level{31};
    std::uint32_t lifetime{};    // ticks until it is removed; 0: until removed
    bool operator==(const AddTicket&) const = default;
};
struct RemoveTicket {
    std::uint32_t ticket{};
    bool operator==(const RemoveTicket&) const = default;
};

// Player inventories use the slot numbers of the player's own window: 0 the
// crafting result, 1-4 the crafting grid, 5-8 armor, 9-35 the main inventory,
// 36-44 the hotbar and 45 the off hand.
inline constexpr std::uint8_t player_slots = 46;
inline constexpr std::uint8_t hotbar_first = 36;
inline constexpr std::uint8_t offhand_slot = 45;
// The crafting table window a player has open holds its result and 3x3 grid
// (window slots 0-9); slot records number them from table_first (after the
// cursor, 46).
inline constexpr std::uint8_t table_slots = 10;
inline constexpr std::uint8_t table_first = 47;
// The stonecutter window a player has open holds its input and result
// (window slots 0-1), recorded as slots 57-58.
inline constexpr std::uint8_t cutter_slots = 2;
inline constexpr std::uint8_t cutter_first = 57;
// The smithing table window: template, base, addition and result (window
// slots 0-3), recorded as slots 59-62.
inline constexpr std::uint8_t smith_slots = 4;
inline constexpr std::uint8_t smith_first = 59;
// The grindstone window: two inputs and the result (window slots 0-2),
// recorded as slots 63-65.
inline constexpr std::uint8_t grind_slots = 3;
inline constexpr std::uint8_t grind_first = 63;
// The loom window: banner, dye, pattern item and result (window slots
// 0-3), recorded as slots 66-69.
inline constexpr std::uint8_t loom_slots = 4;
inline constexpr std::uint8_t loom_first = 66;
// The anvil window: the left and right inputs and the result (window
// slots 0-2), recorded as slots 70-72.
inline constexpr std::uint8_t anvil_slots = 3;
inline constexpr std::uint8_t anvil_first = 70;
// The enchanting table window: the item and the lapis (window slots 0-1),
// recorded as slots 73-74.
inline constexpr std::uint8_t enchant_slots = 2;
inline constexpr std::uint8_t enchant_first = 73;
// The player's ender inventory, which every ender chest's window shows to
// the player who opens it (window slots 0-26), recorded as slots 75-101.
inline constexpr std::uint8_t ender_slots = 27;
inline constexpr std::uint8_t ender_first = 75;
// The cartography table window: the map, the paper, empty map or glass pane
// beside it, and the result (window slots 0-2), recorded as slots 102-104.
inline constexpr std::uint8_t cartography_slots = 3;
inline constexpr std::uint8_t cartography_first = 102;
// The beacon window: the payment (window slot 0), recorded as slot 105.
inline constexpr std::uint8_t beacon_slots = 1;
inline constexpr std::uint8_t beacon_first = 105;
// The two extra player equipment slots of protocol 772 have no window
// indices. Slot receipts place them after the last menu allocation.
inline constexpr std::uint8_t extra_equipment_first = beacon_first + beacon_slots;
inline constexpr std::uint8_t extra_equipment_slots = 2; // body, saddle
// The longest name an anvil gives, in UTF-16 code units as the protocol
// counts them (minecraft.wiki "Anvil").
inline constexpr std::size_t max_item_name = 50;

[[nodiscard]] constexpr bool owned_slot(std::uint8_t slot) noexcept {
    // The number after the last slot is the cursor.
    return slot <= player_slots || (slot >= ender_first && slot < ender_first + ender_slots) ||
           (slot >= extra_equipment_first && slot < extra_equipment_first + extra_equipment_slots);
}

[[nodiscard]] inline bool valid_read(const SlotRead& read) noexcept {
    return read.player != PlayerKey{} && owned_slot(read.slot) && (!read.stack.empty() || read.stack == ItemStack{});
}

// A creative player or a command sets a slot of an inventory (an empty stack
// clears it). The number after the last slot is the cursor, for /clear.
struct SetPlayerSlot {
    PlayerKey player;
    std::uint8_t slot{};
    ItemStack stack;
    bool extra{}; // tag 127, body and saddle only
    bool ender{}; // tag 198, personal ender storage only
    // Tag 315: refused for a dead player, whose stacks already lie on the
    // ground, and when `read` no longer holds. Ender storage outlives a death.
    bool guarded{};
    std::optional<SlotRead> read{};
    bool operator==(const SetPlayerSlot&) const = default;
};

// A player's click on a block face, resolved when it is applied, against the
// state that earlier commands of the same tick left, including the item in
// the clicking hand's slot. Admission checks only what the world does not
// decide: which of the two possible positions, the clicked block or its
// neighbor on the face, the player reaches (`reach`) and which no player
// stands in (`free`). When applied:
// - a usable block is used, unless the player sneaks while holding an item;
// - otherwise the held item places its block, oriented by the player's facing
//   and the face: it replaces the clicked block if that one is replaceable,
//   or goes next to it, if that position is reached, free when the block has
//   collision, replaceable and supports the block. In survival the item is
//   used up.
enum class CartItem : std::uint8_t { standard, furnace, tnt, command };
struct PlayerUse {
    PlayerKey player;
    std::uint8_t slot{};                  // the clicking hand's inventory slot (36-44 or 45)
    BlockPos pos;                         // the clicked block
    Direction face{};                     // the clicked face
    Direction horizontal{Direction::north}; // the player's horizontal facing
    Direction look{Direction::north};     // the player's facing, including up and down
    bool sneaking{};
    bool survival{};
    std::uint8_t reach{};                 // bit 0: `pos`, bit 1: its neighbor on `face`
    std::uint8_t free{};                  // bit 0: `pos`, bit 1: its neighbor, free of players
    // Where the click hit `pos`, within the block (0 to 1 on each axis).
    float cursor_x{0.5f};
    float cursor_y{0.5f};
    float cursor_z{0.5f};
    // The player's yaw in degrees (0 south, 90 west), for blocks that turn to
    // the player in sixteen steps.
    float yaw{};
    // Whether the held item's enchantments spare it the wear of this use
    // (unbreaking: the server's draw; client/ench_unbreaking).
    bool spared{};
    // Use this stream with the stack at execution. Zero is a stream, and
    // a stream cannot be combined with a precomputed spared result.
    std::optional<std::uint64_t> wear_stream{};
    // Captured by the session before admission. A running item group
    // blocks item actions, but the clicked block can still respond.
    bool cooling{};
    // The frozen command phase admits only a firework launch. If the
    // stack or block changed, a different use cannot take its place.
    bool launch_only{};
    // A captured jukebox interaction cannot turn into an item use or a
    // placement if an earlier command changes the block or held stack.
    bool jukebox_only{};
    bool flower_pot_only{};
    bool tripwire_only{}; // v15, hand placement against a surface with no competing action
    bool decorated_pot_only{}; // v15, hand insertion into an existing decorated pot
    bool sponge_only{}; // v15, place a dry or wet sponge on a plain surface
    bool ring_bell_only{};
    bool mount_bell_only{};
    bool cook_only{}; // v15, insert into an existing campfire
    bool place_campfire_only{};
    bool scaffold_only{}; // v15, place or extend scaffolding
    bool scaffold_inside{}; // the client hit this scaffold from inside it
    bool sign_only{}; // v15, interact with an existing sign
    bool place_sign_only{}; // v15, sign placement on a plain surface
    bool cart_only{}; // v15, place the held cart on the addressed rail
    // A nonzero id requests only this item on an adjacent air cell.
    // The selected rules check the allowlist and the execution-time stack.
    std::uint16_t place_item{};
    CartItem cart_item{}; // tag 165 on a rail, independent of the plain surface item
    bool trial_egg_only{}, vault_key_only{}; // tags 174 and 175, one specific interaction
    // A creative player who may not place blocks reserved for operators
    // (extended tag 308). In survival nobody places them.
    bool barred{};
    bool brush_only{}; // One stroke at the current ray hit, tag 254.
    [[nodiscard]] bool block_only() const noexcept {
        return brush_only || jukebox_only || flower_pot_only || tripwire_only || decorated_pot_only ||
               sponge_only || ring_bell_only || mount_bell_only || cook_only || place_campfire_only || scaffold_only ||
               sign_only || place_sign_only || place_item || trial_egg_only || vault_key_only;
    }
    [[nodiscard]] bool restricted() const noexcept { return launch_only || cart_only || block_only(); }
    bool operator==(const PlayerUse&) const = default;
};
// The block a player's view meets first: the block, the face it enters and
// where it hits it (0 to 1 on each axis).
struct BlockHit {
    BlockPos pos;
    Direction face{};
    float cursor_x{};
    float cursor_y{};
    float cursor_z{};
    bool operator==(const BlockHit&) const = default;
};
// The square around the world spawn in which a player may not change blocks,
// at any height.
struct SpawnGuard {
    std::int32_t x{}, z{}, radius{};
    [[nodiscard]] constexpr bool covers(BlockPos p) const noexcept {
        const auto away = [](std::int64_t a, std::int64_t b) { return a > b ? a - b : b - a; };
        return away(p.x, x) <= radius && away(p.z, z) <= radius;
    }
    bool operator==(const SpawnGuard&) const = default;
};
// A player uses the held item along their view rather than on a block (a
// bucket), resolved when applied. The view starts at `eye` and goes `reach`
// blocks along `yaw` and `pitch` (degrees: yaw 0 south and 90 west, pitch 90
// straight down). Tag 26 uses the recorded click, including a missing target.
// Tag 67 records only the ray and requires an empty hit. An empty bucket
// takes the first fluid source on the view before that block, or from the
// block; a filled one pours into the block or beside it. In survival the
// bucket changes in the hand. A piece of armor or an elytra is put on,
// swapping with what is worn in its slot, in every game mode but over a
// piece whose enchantment keeps it on (the curse of binding) in survival;
// outside survival with nothing worn there a copy goes on and the hand keeps
// it.
struct PlayerUseItem {
    PlayerKey player;
    std::uint8_t slot{}; // the using hand's inventory slot (36-44 or 45)
    Vec3 eye;
    float yaw{};
    float pitch{};
    double reach{};
    bool survival{};
    std::optional<BlockHit> hit;
    bool trace_view{};
    bool fish_bucket{}; // tag 116 reserves a live-eye release for the current fish bucket
    bool extra{}; // tag 128, exchange with a body or saddle slot
    std::optional<SpawnGuard> guard{}; // tag 309, for a player it binds
    bool operator==(const PlayerUseItem&) const = default;
};
// A player breaks a block, resolved when applied: air and piston parts
// cannot be broken. In survival the block drops what the held tool harvests,
// containers drop their contents, and the tool wears unless its enchantments
// spare it (`spared`: unbreaking, the server's draw; client/ench_unbreaking).
struct PlayerBreak {
    PlayerKey player;
    BlockPos pos;
    bool survival{};
    std::uint8_t slot{hotbar_first}; // the main hand's inventory slot
    bool spared{};
    // Use this stream with the stack at execution. Zero is a stream, and
    // a stream cannot be combined with a precomputed spared result.
    std::optional<std::uint64_t> wear_stream{};
    bool operator==(const PlayerBreak&) const = default;
};
// A player picks up an item entity they touch; applied only once its pickup
// delay is over, as far as the inventory has room. `selected` is the main
// hand's inventory slot, which items fill first. A creative player takes the
// whole entity even without room.
struct PickUp {
    PlayerKey player;
    EntityId entity;
    std::uint8_t selected{};
    bool creative{};
    bool operator==(const PickUp&) const = default;
};
// A player drops one item (or the whole stack) of an inventory slot, spawned
// at `position` with `velocity` and a pickup delay of 40 ticks.
struct DropItem {
    PlayerKey player;
    std::uint8_t slot{};
    bool whole_stack{};
    Vec3 position;
    Vec3 velocity;
    // Drop a whole stack from this bundle entry. -1 drops the held item.
    std::int32_t bundle_index{-1};
    bool operator==(const DropItem&) const = default;
};

// A click in a player's open window, applied by the rules as the target
// version's container menus apply it: the player's own window (no
// container) or the menu of the container at `container` (a chest, a double
// chest or a hopper), followed by the player's inventory. `mode` and `button`
// are the protocol's click type and button; slot -999 is outside the window.
// Items thrown out of the window spawn at `drop_position` with `drop_velocity`.
struct ContainerClick {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::int16_t slot{};
    std::uint8_t button{};
    std::uint8_t mode{};
    bool creative{};
    Vec3 drop_position;
    Vec3 drop_velocity;
    // A highlighted entry for a secondary click. -1 uses the default.
    std::int32_t bundle_index{-1};
    // A moving container is addressed by its entity identity. A block
    // underneath cannot become a fallback destination. This field also
    // addresses chest boats and both slots of a horse or camel.
    EntityId cart{};
    bool operator==(const ContainerClick&) const = default;
};
// A player closes their window: the carried stack and the crafting grids
// (the own window's and an open crafting table's) go back into the
// inventory; what does not fit drops. When `drop` (the player left, or a
// dead player's body went), they are all thrown instead, the carried stack
// first, as the target versions throw a dead player's menus
// (client/ench_curses) and drop a departed player's (that order not
// recorded for them).
// `container` is the window's block: a container the player views (a chest)
// loses the player as a viewer.
struct CloseContainer {
    PlayerKey player;
    Vec3 drop_position;
    Vec3 drop_velocity;
    bool drop{};
    std::optional<BlockPos> container{};
    // Only a mobile menu closes without a fixed block or a departure.
    EntityId cart{};
    bool operator==(const CloseContainer&) const = default;
};

// A player dies: the inventory (hotbar, main inventory, armor, off hand)
// drops around `position` (the eyes less 0.3), but its stacks with an
// enchantment that makes them vanish (the curse of vanishing), which are
// gone. The crafting grids and the carried stack stay for the window's close
// when the body goes (`CloseContainer` with `drop`; client/ench_curses).
// Before v15, items dropped outside the build limits are lost.
struct PlayerDeath {
    PlayerKey player;
    Vec3 position;
    bool operator==(const PlayerDeath&) const = default;
};

// A player in the command's level: where they are, whether they are a
// spectator and the hotbar slot in their main hand, for the rules that
// depend on players (random ticks near players in 1.21.4; whether a level is
// idle; the maps they hold explore). `present = false` takes them out. A
// player is in at most one level: presence in one removes it from the others.
struct PlayerPresence {
    PlayerKey player;
    Vec3 position;
    bool spectator{};
    bool present{true};
    std::uint8_t held{}; // 0-8; others are refused
    bool operator==(const PlayerPresence&) const = default;
};

// The server started (or restarted): every level counts as active at this
// tick, as the target versions' levels do when they are created
// (contracts::idle_level_ticks).
struct LevelsStarted {
    bool operator==(const LevelsStarted&) const = default;
};

// A game rule of the world takes a value. The bundle's schema names the
// rules and their types; a boolean is 0 or 1. Game rules belong to the
// world, not to a level.
inline constexpr std::size_t max_game_rule_name = 64;
// Records store a summoned entity's type in at most 64 characters of a
// resource id.
inline constexpr std::size_t max_entity_type = 64;
[[nodiscard]] inline bool valid_entity_type(std::string_view type) noexcept {
    return !type.empty() && type.size() <= max_entity_type
        && std::ranges::all_of(type, [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == ':'; });
}
struct SetGameRule {
    std::string name;
    std::int32_t value{};
    bool operator==(const SetGameRule&) const = default;
};

// The world's day time (ticks; 24000 a day) takes a value, never negative.
// Like the game rules it belongs to the world: only the overworld has a
// daylight cycle.
struct SetDayTime {
    std::int64_t time{};
    bool operator==(const SetDayTime&) const = default;
};

// The world's weather is set as /weather sets it (gameplay/weather.hpp):
// clear, rain or thunder for a duration in ticks, or the kind's default
// duration, drawn by the rules, when it is 0.
enum class WeatherKind : std::uint8_t { clear, rain, thunder };
inline constexpr std::uint8_t weather_kind_count = 3;
struct SetWeather {
    WeatherKind kind{};
    std::int32_t duration{};
    bool operator==(const SetWeather&) const = default;
};

// The world's difficulty takes a value: 0 peaceful, 1 easy, 2 normal, 3
// hard. Like the game rules it belongs to the world.
inline constexpr std::uint8_t max_difficulty = 3;
// Only the server may bind an authenticated or explicitly offline
// login name. The same binding is replayed before a scheduled command
// can select the player or address its scoreboard holder by name.
struct BindPlayerName {
    PlayerKey player{};
    std::string name;
    [[nodiscard]] static bool legal(std::string_view name) noexcept {
        if (name.empty() || name.size() > 16) return false;
        for (const auto c : name) if (!(('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') ||
            ('0' <= c && c <= '9') || c == '_')) return false;
        return true;
    }
    [[nodiscard]] bool valid() const noexcept { return player != PlayerKey{} && legal(name); }
    bool operator==(const BindPlayerName&) const = default;
};

struct SetCommandBlocks {
    bool enabled{};
    bool force_modes{}; // tag 202, include forced default mode changes in scheduled commands
    bool operator==(const SetCommandBlocks&) const = default;
};

// What the operator of the server decides about the whole world.
struct HostRules {
    static constexpr std::int32_t max_size = 29'999'984, default_chain = 1'000'000;
    bool hardcore{};   // always hard, and the dead come back as spectators
    bool pvp{true};    // players may wound players
    bool nether{true}; // portals lead into the Nether
    // The farthest coordinate at which a Nether portal lets anyone out.
    std::int32_t size{max_size};
    // Neighbor updates one change may cause. The default leaves the limit to
    // the bundle, and a negative number removes it.
    std::int32_t chain{default_chain};
    [[nodiscard]] constexpr bool valid() const noexcept { return size >= 1 && size <= max_size; }
    bool operator==(const HostRules&) const = default;
};
struct SetHostRules {
    HostRules rules;
    bool operator==(const SetHostRules&) const = default;
};

// A data command changes an existing cell, preserving state and
// insertion order. Reject stale or mixed projections as a unit.
struct ChangeBlockData {
    struct Output {
        std::int32_t before{}, after{};
        bool operator==(const Output&) const = default;
    };
    BlockPos pos{};
    CommandRecord before{}, after{};
    std::optional<Output> output{};
    [[nodiscard]] bool valid() const noexcept {
        if (!within_border(pos) || pos.y < -4096 || pos.y >= 4096) return false;
        if (output) return !before && !after && output->before != output->after;
        return before && after && before != after && before->valid() && after->valid();
    }
    bool operator==(const ChangeBlockData&) const = default;
};

struct EditCommandBlock {
    PlayerKey player{};
    BlockPos pos{};
    CommandBlockMode mode{};
    std::string command;
    bool track{}, conditional{}, automatic{};
    EntityId cart{};
    [[nodiscard]] bool valid() const noexcept {
        if (cart.value && (pos != BlockPos{} || mode != CommandBlockMode::sequence || conditional || automatic)) return false;
        return player != PlayerKey{} && within_border(pos) && pos.y >= -4096 && pos.y < 4096 &&
            mode <= CommandBlockMode::redstone && utf16_length(command, CommandMemory::max_command).has_value();
    }
    bool operator==(const EditCommandBlock&) const = default;
};

// What an operator sent from the window of a structure block or a jigsaw
// block. The host has checked the permission; the simulation checks the
// block. Extended tag 308.
struct EditEditor {
    static constexpr std::int32_t max_levels = 256; // Circuit capacity of one generation
    PlayerKey player{};
    BlockPos pos{};
    editor::Action action{};
    editor::Record cell{}; // the fields of the window; none for `generate`
    // `generate`: the levels asked for and whether jigsaw blocks remain.
    std::int32_t levels{};
    bool keep_jigsaws{};
    // The text that was no name, for the answer to the player.
    std::string refused_name{};
    // `load`: the template of this name in the files of the world, when the
    // host found one that the library does not hold.
    editor::TemplateHandle offered{};
    [[nodiscard]] bool valid() const {
        if (player == PlayerKey{} || !within_border(pos) || pos.y < -4096 || pos.y >= 4096 || action > editor::Action::generate ||
            !utf16_length(refused_name, editor::max_text)) return false;
        if (action == editor::Action::generate)
            return !cell && !offered && refused_name.empty() && levels <= max_levels;
        if (!cell || !cell.valid() || levels || keep_jigsaws) return false;
        if (cell.jigsaw()) return action == editor::Action::update && !offered && refused_name.empty();
        if (!refused_name.empty() && !cell.structure()->name.empty()) return false;
        return !offered || (action == editor::Action::load && !cell.structure()->name.empty() && offered->valid());
    }
    bool operator==(const EditEditor& o) const {
        return player == o.player && pos == o.pos && action == o.action && cell == o.cell && levels == o.levels &&
            keep_jigsaws == o.keep_jigsaws && refused_name == o.refused_name &&
            (offered == o.offered || (offered && o.offered && *offered == *o.offered));
    }
};

struct SetDifficulty {
    std::uint8_t difficulty{};
    bool operator==(const SetDifficulty&) const = default;
};

// A player presses a button of their window (the protocol's container
// button click): a stonecutter's recipe, by its place in the input's list,
// or an enchanting table's offer. `container` is the window's block;
// `creative` whether the player is in creative mode.
struct ContainerButton {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::int32_t button{};
    bool creative{};
    bool operator==(const ContainerButton&) const = default;
};

// A player enables or disables a slot of their window (a crafter's grid
// slot, 0-8). `container` is the window's block.
struct SetSlotEnabled {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::uint8_t slot{};
    bool enabled{};
    bool operator==(const SetSlotEnabled&) const = default;
};

// A player places a recipe of their recipe book into their window: the own
// window's or a crafting table's grid, or a furnace's input, filled from the
// inventory once more (`all`: as many times as fit). `kind` and `recipe` name
// the recipe as TraceKind::recipe_used does (0 crafting, 1 cooking, 2
// stonecutting, 3 smithing, and its index). `container` is the window's block;
// `selected` the main hand's inventory slot, which the grid's items going back
// fill first.
struct PlaceRecipe {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::uint8_t kind{};
    std::uint32_t recipe{};
    bool all{};
    std::uint8_t selected{hotbar_first};
    bool operator==(const PlaceRecipe&) const = default;
};

// The crafting recipes a player knows, from the server's recipe book (for
// the doLimitedCrafting rule): `recipes`, indices of the game data's crafting
// recipes, become known (`known`) or not; with `replace` they are all the
// player knows. Results already shown stay until the grid changes.
inline constexpr std::size_t max_known_recipes = 65536;
struct KnowRecipes {
    PlayerKey player;
    std::vector<std::uint32_t> recipes;
    bool known{true};
    bool replace{};
    // A v15 player journal and its crafting projection change together.
    // Legacy crafting-only inputs still use their original representation.
    std::optional<Knowledge> journal{};
    bool operator==(const KnowRecipes&) const = default;
};

// A player chooses a beacon's powers in its window (the set_beacon packet):
// with a payment in the window's slot, the payment is used up and the beacon
// at `container` takes the powers, by effect id (one that is not a beacon's
// power counts as none; ids above max_beacon_effect are not admitted).
inline constexpr std::int32_t max_beacon_effect = 255;
struct SetBeacon {
    PlayerKey player;
    std::optional<BlockPos> container;
    std::optional<std::int32_t> primary, secondary;
    bool operator==(const SetBeacon&) const = default;
};

// A player finishes eating or drinking the stack in a hand's slot (36-44 or
// 45), applied while that slot holds the item of `stack` (as the server saw
// it when the use ended) with the same damage and components, whatever its
// count: outside creative mode one of it is used up, and what it leaves (a
// bowl, a bucket, a glass bottle) takes its place, or with some of the stack
// left goes into the inventory (the selected hotbar slot first), thrown from
// `eye` without room.
struct ConsumeItem {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    ItemStack stack;
    bool creative{};
    Vec3 eye;
    // Tag 57 resolves the held item's components during consumption. Tag
    // 42 retains separate follow-up effect commands in existing histories.
    bool with_components{};
    // Tag 100 resolves food, consumable and use_remainder together. It
    // also applies any supported potion, stew or bottle effects once.
    bool resolved{};
    bool operator==(const ConsumeItem&) const = default;
};

// A player is hurt by damage that armor reduces (client/fire): each piece
// worn in an armor slot (5-8) that wears when its wearer is hurt (armor and
// the turtle shell; not the elytra) loses `amount` durability less the
// points its enchantments spare it (`spared`, by slot from the helmet's:
// unbreaking, the server's draws; client/ench_unbreaking), breaking at its
// durability; with `fire` (damage of the is_fire tag) the pieces that
// resist fire (netherite) are left alone.
inline constexpr std::int32_t max_armor_wear = 1 << 20;
struct WearArmor {
    PlayerKey player;
    std::int32_t amount{1};
    bool fire{};
    std::array<std::int32_t, 4> spared{};
    bool operator==(const WearArmor&) const = default;
};

// A held or worn item wears (client/combat: a weapon by an attack that
// hurt; client/shield: a shield by an attack it blocked; client/ench_thorns:
// a piece or a held item of thorns by its effect): the stack in `slot` (a
// hotbar slot, the off hand or an armor slot), while it is still of `item`,
// loses `amount` durability if it has any, breaking at its durability.
inline constexpr std::int32_t max_held_wear = 1 << 20;
struct WearHeld {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    std::uint16_t item{};
    std::int32_t amount{1};
    bool operator==(const WearHeld&) const = default;
};

// A player who died without keepInventory loses their experience
// (client/xp_death): unless they were a spectator (`drops` false), 7 points
// for each of their levels, at most 100, drop as orbs at `at` (the server
// gives their feet: Circuit's choice), after the items; their levels, points
// and progress are gone.
inline constexpr std::int32_t max_death_experience = 100;
struct LoseExperience {
    PlayerKey player;
    Vec3 at;
    bool drops{};
    bool operator==(const LoseExperience&) const = default;
};

// A player swaps the stacks of the main hand (`slot`, a hotbar slot) and the
// off hand (the swap key).
struct SwapHands {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    bool operator==(const SwapHands&) const = default;
};

// A player edits the book and quill in a hotbar slot or the off hand (the
// edit_book packet): its pages become `pages`; with a title it is signed and
// becomes a written book by `author`. Another stack there is left alone.
inline constexpr std::size_t max_book_pages = 100;
inline constexpr std::size_t max_page_units = 1024; // UTF-16 code units
inline constexpr std::size_t max_title_units = 32;
inline constexpr std::size_t max_author_bytes = 64;
struct EditBook {
    PlayerKey player;
    std::uint8_t slot{hotbar_first};
    std::vector<std::string> pages;
    std::optional<std::string> title;
    std::string author;
    bool operator==(const EditBook&) const = default;
};

// A player types a name into their anvil window (UTF-8, at most
// max_item_name UTF-16 code units; empty removes a name).
struct RenameItem {
    PlayerKey player;
    std::string name;
    bool creative{};
    bool operator==(const RenameItem&) const = default;
};

// An operator changes a player's experience (the /xp command): `amount`
// levels or points, added or set.
struct ChangeExperience {
    PlayerKey player;
    std::int32_t amount{};
    bool levels{};
    bool set{};
    bool operator==(const ChangeExperience&) const = default;
};

// PlayerPresence authorizes a join or teleport. A client movement request
// instead has to pass the movement checks against the current avatar.
struct PlayerMove {
    PlayerKey player;
    Vec3 position;
    float yaw{}, pitch{};
    bool on_ground{}, sprinting{};
    bool operator==(const PlayerMove&) const = default;
};
// Change only the voluntary key state for later commands and the
// environment in this tick. Tag 58 always presses, tag 66 releases.
struct PlayerSneak {
    PlayerKey player;
    bool held{true};
    bool operator==(const PlayerSneak&) const = default;
};
// Resume or change selection using the latest accepted position. An
// earlier movement in this batch may still be pending when submitted.
struct PlayerResume {
    PlayerKey player;
    std::uint8_t held{};
    bool operator==(const PlayerResume&) const = default;
};
// A forced point is in the command source's dimension. Its coordinate
// domain includes locations above and below the buildable layers.
[[nodiscard]] inline bool valid_spawn_point(BlockPos position, float angle) noexcept {
    return within_border(position) && position.y >= -20'000'000 && position.y < 20'000'000 &&
           angle >= -180.0f && angle < 180.0f && (angle != 0.0f || !std::signbit(angle));
}
struct PlayerWake {
    PlayerKey player;
    bool operator==(const PlayerWake&) const = default;
};

// An explicit overworld override, independent of the generator's
// original spawn. Absence is distinct from a point at the origin.
struct SetWorldSpawn {
    BlockPos position{};
    float angle{};
    [[nodiscard]] bool valid() const noexcept { return valid_spawn_point(position, angle); }
    bool operator==(const SetWorldSpawn&) const = default;
};

// A resolved teleport or rotation in an authorized command. Position
// is absolute for replay. Relative angles retain the transmitted deltas.
// The command envelope names the destination dimension.
struct PlayerTransport {
    enum class Mode : std::uint8_t { teleport, rotate, face };
    struct Look {
        Vec3 point{};
        PlayerKey tracked{};
        bool eyes{};
        bool operator==(const Look&) const = default;
    };
    PlayerKey player{};
    Mode mode{};
    Vec3 position{};
    float yaw{}, pitch{};
    std::uint8_t relative{}; // XYZ, yaw and pitch in the low five bits
    std::optional<Look> look{};
    [[nodiscard]] bool valid() const noexcept {
        if (player == PlayerKey{} || !std::isfinite(yaw) || !std::isfinite(pitch) || relative >= 32)
            return false;
        if (look && (!finite(look->point) || (look->eyes && look->tracked == PlayerKey{}))) return false;
        if (mode == Mode::teleport)
            return within_border(position) && std::abs(position.y) <= 4096 &&
                   yaw >= -180 && yaw < 180 && pitch >= -180 && pitch < 180 &&
                   (!look || ((relative & 24) == 24 && !yaw && !pitch));
        if (relative || position != Vec3{}) return false;
        if (mode == Mode::rotate) return !look;
        return mode == Mode::face && look && pitch >= -90 && pitch <= 90;
    }
    bool operator==(const PlayerTransport&) const = default;
};

struct SetPlayerSpawn {
    PlayerKey player;
    BlockPos position;
    float angle{};
    bool operator==(const SetPlayerSpawn&) const = default;
};
// The session supplies the fallback for a dead avatar or a return from the End.
struct PlayerRespawn {
    PlayerKey player;
    Vec3 position;
    bool operator==(const PlayerRespawn&) const = default;
};
// The session resolves a visible network ID before admission. The
// command stores the simulation ID and checks the current hand on use.
struct PlayerUseAnimal {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{}; // 0 main hand, 1 off hand
    bool inspect_hand{}; // tag 68 chooses the interaction from the current stack
    bool sneaking{}; // tag 216 records secondary use on a mount
    std::optional<float> hit_height{}; // tag 219, entity-relative stand click
    // A knot has no persistent entity id. Replay addresses its fence.
    std::optional<BlockPos> knot{};
    bool punch_knot{}, click_fence{};
    bool operator==(const PlayerUseAnimal&) const = default;
};
// Feeding is a separate recorded action. Tag 64 always uses a bucket.
struct PlayerFeedAnimal {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{};
    bool operator==(const PlayerFeedAnimal&) const = default;
};
// Only the session knows the elapsed ticks since the last swing or change
// of held item, and which shield the target has been using for five ticks.
// The rule tick validates the slot, stack, direction, modes and positions.
struct PlayerAttack {
    PlayerKey player, target;
    std::int32_t charge_ticks{};
    std::uint8_t shield_slot{255}; // 255 when not blocking
    bool sprinting{};
    bool operator==(const PlayerAttack&) const = default;
};
// One operator grant per recipient. Split at the effective stack limit
// during execution so a partial insert cannot discard the overflow.
struct PlayerGive {
    PlayerKey player;
    ItemStack unit;
    std::uint16_t count{};
    std::uint64_t stream{};
    bool crouching{};
    bool operator==(const PlayerGive&) const = default;
};
// The target is a simulation identity, never a connection's entity number.
struct PlayerAttackAnimal {
    PlayerKey player;
    EntityId target;
    std::int32_t charge_ticks{};
    bool sprinting{};
    // Network id relative to a dragon root. Zero retains tag 88 and
    // cannot address any of the eight dragon parts.
    std::uint8_t dragon_part{};
    bool operator==(const PlayerAttackAnimal&) const = default;
};
// Active guard in this tick. The view measures the raise delay. Keep
// the slot explicit so replay can recheck the actual hand on impact.
struct PlayerShield {
    PlayerKey player;
    std::uint8_t slot{};
    bool operator==(const PlayerShield&) const = default;
};
// A middle click that moves stacks. It names what the click saw, so that a
// player who died or whose slots changed since then loses and gains nothing.
struct PlayerPick {
    static constexpr std::uint8_t none = 255;
    PlayerKey player;
    std::uint8_t hotbar{};     // 0 to 8, the slot that receives the stack
    std::uint8_t source{none}; // the row slot that holds it, or none for a new one in creative mode
    std::uint8_t spare{none};  // the empty row slot that takes the old stack in creative mode
    ItemStack stack;           // what the click asks for
    ItemStack old;             // what the hotbar slot held
    [[nodiscard]] bool valid() const noexcept {
        const auto row = [](std::uint8_t slot) { return slot >= 9 && slot < hotbar_first; };
        return player != PlayerKey{} && hotbar < 9 && stack.item && stack.count && (source == none || row(source)) &&
               (spare == none || (row(spare) && source == none && old.item && old.count));
    }
    bool operator==(const PlayerPick&) const = default;
};
// Release a drawn bow. The server measures the hold and chooses the
// random stream. The simulation derives the launch from the player's
// current position, pose, mode, bow and available ammunition.
struct PlayerBow {
    PlayerKey player;
    std::uint8_t slot{};
    std::uint16_t ticks{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerBow&) const = default;
};
// Positive ticks release the latch after charging an empty crossbow.
// Zero fires a previously loaded stack. Recheck both states in command
// order so a stale fire input cannot start a new charge.
struct PlayerCrossbow {
    PlayerKey player;
    std::uint8_t slot{};
    std::uint16_t ticks{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerCrossbow&) const = default;
};
// Release the hand after the measured hold. The selected item and
// the player's environment determine whether this throws or spins.
struct PlayerTrident {
    PlayerKey player;
    std::uint8_t slot{};
    std::uint16_t ticks{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerTrident&) const = default;
};
// A client-only action already observed by the server. Each accepted
// record represents exactly one occurrence, never an arbitrary counter.
// The first blow against a block that answers it before it breaks: a note
// block plays. The breaking itself stays PlayerBreak.
struct PlayerHitBlock {
    PlayerKey player{};
    BlockPos pos{};
    bool operator==(const PlayerHitBlock&) const = default;
    [[nodiscard]] constexpr bool valid() const noexcept {
        return player != PlayerKey{} && within_border(pos) && pos.y >= -4096 && pos.y <= 4095;
    }
};
enum class StatisticAction : std::uint8_t { leave, death_screen };

// Boarding and feeding share PlayerUseAnimal. Only the controlling
// passenger can submit a movement sample or a jump request.
struct PlayerMount {
    enum class Action : std::uint8_t { leave, open, jump, release, move, boost };
    PlayerKey player{};
    EntityId target{};
    Action action{};
    std::uint8_t data{}; // jump strength, on-ground bit or boost hand
    Vec3 position{};
    float yaw{}, pitch{};
    bool operator==(const PlayerMount&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        if (player == PlayerKey{} || !target.value || target.value == UINT64_MAX || action > Action::boost) return false;
        if (action == Action::move) return data <= 1 && within_border(position) &&
            position.y >= -4096 && position.y <= 4096 && std::isfinite(yaw) && std::abs(pitch) <= 90.f;
        return position == Vec3{} && !std::signbit(position.x) && !std::signbit(position.y) &&
               !std::signbit(position.z) && !yaw && !pitch && !std::signbit(yaw) && !std::signbit(pitch) &&
               (action == Action::jump ? data <= 100 : action == Action::boost ? data <= 1 : !data);
    }
};

struct PlayerBoat {
    enum class Action : std::uint8_t { place, board, leave, open, strike, paddles, move, rail_input };
    PlayerKey player{};
    EntityId target{};
    Action action{};
    // Placement carries the inventory slot. Board and open carry the hand.
    // Paddles carry left and right bits. Movement carries the on-ground bit.
    // Rail input retains the four horizontal player input bits.
    std::uint8_t data{};
    std::int32_t charge_ticks{};
    Vec3 position{};
    float yaw{}, pitch{};
    bool operator==(const PlayerBoat&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        if (player == PlayerKey{} || target.value == UINT64_MAX ||
            (action == Action::place) != (target.value == 0)) return false;
        if (action == Action::strike ? charge_ticks < 0 : charge_ticks != 0) return false;
        if (action != Action::move && (position != Vec3{} || std::signbit(position.x) ||
                                      std::signbit(position.y) || std::signbit(position.z))) return false;
        if (!std::isfinite(yaw) || !std::isfinite(pitch)) return false;
        if (action != Action::place && action != Action::move &&
            (yaw || pitch || std::signbit(yaw) || std::signbit(pitch))) return false;
        switch (action) {
        case Action::place: return data >= hotbar_first && data <= offhand_slot;
        case Action::leave:
        case Action::strike: return data == 0;
        case Action::open:
        case Action::board: return data <= 1;
        case Action::paddles: return data <= 3;
        case Action::rail_input: return data <= 15;
        case Action::move: return data <= 1 && std::abs(pitch) <= 90.f && within_border(position) &&
                                  position.y >= -4096 && position.y <= 4096;
        }
        return false;
    }
};

struct PlayerCart {
    PlayerKey player;
    EntityId target;
    std::uint8_t hand{};
    bool attack{};
    std::int32_t charge_ticks{};
    bool stoke{}; // tag 166, use either hand to refuel or redirect a furnace cart
    bool operator==(const PlayerCart&) const = default;
};

// A successful instrument use reaches vibration listeners even when
// nobody else is in range to hear the client sound.
struct PlayerHorn {
    PlayerKey player{};
    std::uint8_t slot{};
    bool operator==(const PlayerHorn&) const = default;
    [[nodiscard]] constexpr bool valid() const noexcept {
        return player != PlayerKey{} && slot >= hotbar_first && slot <= offhand_slot;
    }
};

struct PlayerSignUpdate {
    PlayerKey player{};
    BlockPos pos{};
    bool front{};
    std::array<std::string, 4> lines{};
    bool operator==(const PlayerSignUpdate&) const = default;
    [[nodiscard]] constexpr bool valid() const noexcept {
        if (player == PlayerKey{} || !within_border(pos) || pos.y < -4096 || pos.y > 4095) return false;
        for (const auto& line : lines)
            if (!utf16_length(line, 384)) return false;
        return true;
    }
};

struct PlayerStatistic {
    PlayerKey player{};
    StatisticAction action{};
    bool operator==(const PlayerStatistic&) const = default;
    [[nodiscard]] constexpr bool valid() const noexcept {
        return player != PlayerKey{} && action <= StatisticAction::death_screen;
    }
};

// A player's Riptide clock can advance while the level is frozen.
struct PlayerSpinTick {
    PlayerKey player;
    bool operator==(const PlayerSpinTick&) const = default;
};
// One online player turn while level time is stopped. The timestamp and
// simulation root come from admission so repeated turns remain replayable.
struct PlayerFrozenTick {
    PlayerKey player;
    bool operator==(const PlayerFrozenTick&) const = default;
};
// A glide request carries no client-supplied equipment or velocity.
// A boost consumes the actual rocket from the selected hand.
struct PlayerGlide {
    PlayerKey player;
    bool operator==(const PlayerGlide&) const = default;
};
struct PlayerBoost {
    PlayerKey player;
    std::uint8_t slot{};
    std::uint64_t stream{};
    bool operator==(const PlayerBoost&) const = default;
};
// The current line decides whether using a rod casts or reels. The
// input never names a catch, a target or an existing bobber.
struct PlayerFishing {
    PlayerKey player;
    std::uint8_t slot{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerFishing&) const = default;
};
// An instantaneous throw carries the rotation from the use packet.
// The simulation resolves the player, hand, position and mode on use.
enum class ThrownItem : std::uint8_t { snowball, egg, bottle, pearl, splash, wind_charge, lingering };
template<ThrownItem Kind>
struct PlayerThrow {
    PlayerKey player;
    std::uint8_t slot{};
    float yaw{}, pitch{};
    std::uint64_t stream{};
    bool operator==(const PlayerThrow&) const = default;
};
using PlayerSnowball = PlayerThrow<ThrownItem::snowball>;
using PlayerEgg = PlayerThrow<ThrownItem::egg>;
using PlayerBottle = PlayerThrow<ThrownItem::bottle>;
using PlayerPearl = PlayerThrow<ThrownItem::pearl>;
using PlayerLingering = PlayerThrow<ThrownItem::lingering>;
using PlayerSplash = PlayerThrow<ThrownItem::splash>;
using PlayerWindCharge = PlayerThrow<ThrownItem::wind_charge>;
// Default for later first joins. Existing avatars have their own game mode.
struct SetDefaultGameMode {
    std::uint8_t mode{};
    bool operator==(const SetDefaultGameMode&) const = default;
};
struct PlayerMode {
    PlayerKey player;
    std::uint8_t mode{};
    // Tag 50 with mode 2 was a rejected input. Keep it distinct in old logs.
    bool adventure{};
    // Dedicated server override. Unlike a personal change it may also
    // apply while the owner is on the death screen or awaiting credits.
    bool forced{};
    bool operator==(const PlayerMode&) const = default;
};
struct PlayerHurt {
    PlayerKey player;
    float amount{};
    std::uint8_t kind{};
    bool operator==(const PlayerHurt&) const = default;
};
struct PlayerEffect {
    PlayerKey player;
    std::uint8_t id{};
    std::int32_t amplifier{}, duration{}; // 0 removes, -1 is infinite
    bool hidden{}, ambient{}; // hidden suppresses both particles and icon
    bool operator==(const PlayerEffect&) const = default;
};

struct CommandKinds : Alternatives<SetBlock, UseBlock, InsertItem, SpawnItem, RemoveEntity, AddTicket, RemoveTicket,
                                   PlayerUse, PlayerBreak, SetPlayerSlot, PickUp, DropItem, ContainerClick, CloseContainer,
                                   PlayerDeath, PlayerPresence, LevelsStarted, SetGameRule, SetDayTime, SetWeather, SummonEntity, PlayerUseItem,
                                   SetDifficulty, ContainerButton, SetSlotEnabled, RenameItem, ChangeExperience, PlaceRecipe, KnowRecipes, EditBook, SwapHands,
                                   SetBeacon, ConsumeItem, WearArmor, WearHeld, LoseExperience, PlayerMove, PlayerMode, PlayerHurt, PlayerEffect,
                                   PlayerResume, PlayerRespawn, PlayerAttack, PlayerSneak, SpawnAnimal, PlayerUseAnimal, PlayerFeedAnimal,
                                   ScoreMutation, BossMutation, SetPlayerSpawn, PlayerWake, SetDefaultGameMode, PlayerBow, PlayerShield,
                                   PlayerGive, PlayerAttackAnimal, PlayerSnowball, PlayerEgg, PlayerBottle, PlayerPearl, CommandStorage,
                                   PlayerSplash, SpawnZombie, PlayerCrossbow, PlayerTrident, PlayerSpinTick, SpawnSkeleton, SpawnFish, PlayerFrozenTick,
                                   PlayerGlide, PlayerBoost, SpawnCreeper, PlayerIgniteCreeper, StoredPlacement, PlayerFishing, SpawnSpider,
                                   SpawnGroundMob, ResolveLoot, PlayerStatistic, LootGrant, PlayerSignUpdate, PlayerHorn, PlayerCart, SetCommandBlocks, EditCommandBlock, BindPlayerName, ChangeBlockData, PlayerWindCharge, PlayerLingering, PlayerTransport, SetWorldSpawn, PlayerBoat, SpawnResident, PlayerVisit, PlayerMerchant, PlayerMount, WaypointChange, SetHostRules, EditEditor, WorldBorderChange, PlayerPick, PlayerHitBlock> {};
using CommandBody = OneOf<CommandKinds>;
extern template class OneOf<CommandKinds>; // commands.cpp

// Admission order is the recorded decision that orders inputs from different
// sources. Network arrival timing on a particular thread never orders commands.
// A command acts in one level: its positions, tickets and entities are that
// level's. Player inventories belong to no level.
struct Command {
    std::uint64_t admission{};
    CommandBody body;
    DimensionId dimension{};
    bool operator==(const Command&) const = default;
};

// Tags from 59 onward require a player history. The corresponding direct
// writes and precomputed wear decisions keep their old behavior.
[[nodiscard]] constexpr bool player_extension(const CommandBody& body) noexcept {
    if (const auto* update = contracts::get_if<KnowRecipes>(&body); update && update->journal) return true;
    if (contracts::holds_alternative<LootGrant>(body) || contracts::holds_alternative<PlayerSignUpdate>(body)) return true;
    if (const auto* close = contracts::get_if<CloseContainer>(&body)) return close->cart.value != 0;
    if (contracts::holds_alternative<PlayerCart>(body) || contracts::holds_alternative<PlayerBoat>(body) ||
        contracts::holds_alternative<PlayerMount>(body)) return true;
    if (contracts::holds_alternative<PlayerTransport>(body)) return true;
    if (contracts::holds_alternative<SetWorldSpawn>(body)) return true;
    if (contracts::holds_alternative<WorldBorderChange>(body) || contracts::holds_alternative<PlayerPick>(body)) return true;
    if (contracts::holds_alternative<SetCommandBlocks>(body) || contracts::holds_alternative<EditCommandBlock>(body)) return true;
    if (contracts::holds_alternative<SetHostRules>(body)) return true;
    if (contracts::holds_alternative<BindPlayerName>(body)) return true;
    if (contracts::holds_alternative<ChangeBlockData>(body)) return true;
    if (contracts::holds_alternative<WaypointChange>(body)) return true;
    if (contracts::holds_alternative<EditEditor>(body)) return true;
    if (contracts::holds_alternative<PlayerHorn>(body)) return true;
    if (contracts::holds_alternative<ResolveLoot>(body) || contracts::holds_alternative<PlayerStatistic>(body) ||
        contracts::holds_alternative<PlayerHitBlock>(body)) return true;
    if (contracts::holds_alternative<PlayerFishing>(body)) return true;
    if (contracts::holds_alternative<StoredPlacement>(body)) return true;
    if (contracts::holds_alternative<PlayerGive>(body) || contracts::holds_alternative<PlayerAttackAnimal>(body)) return true;
    if (contracts::holds_alternative<PlayerSnowball>(body) || contracts::holds_alternative<PlayerEgg>(body) ||
        contracts::holds_alternative<PlayerBottle>(body) || contracts::holds_alternative<PlayerPearl>(body) ||
        contracts::holds_alternative<PlayerLingering>(body) ||
        contracts::holds_alternative<PlayerSplash>(body) || contracts::holds_alternative<PlayerWindCharge>(body)) return true;
    if (contracts::holds_alternative<PlayerBow>(body) || contracts::holds_alternative<PlayerCrossbow>(body) ||
        contracts::holds_alternative<PlayerTrident>(body) || contracts::holds_alternative<PlayerSpinTick>(body) ||
        contracts::holds_alternative<PlayerShield>(body) || contracts::holds_alternative<PlayerFrozenTick>(body) ||
        contracts::holds_alternative<PlayerGlide>(body) || contracts::holds_alternative<PlayerBoost>(body)) return true;
    if (contracts::holds_alternative<SetDefaultGameMode>(body)) return true;
    if (contracts::holds_alternative<PlayerWake>(body) || contracts::holds_alternative<SetPlayerSpawn>(body)) return true;
    if (const auto* mode = contracts::get_if<PlayerMode>(&body)) return mode->adventure || mode->forced;
    if (const auto* key = contracts::get_if<PlayerSneak>(&body)) return !key->held;
    if (const auto* item = contracts::get_if<InsertItem>(&body)) return item->replace || item->read;
    if (const auto* item = contracts::get_if<SpawnItem>(&body)) return item->command_summon || item->no_gravity;
    if (const auto* set = contracts::get_if<SetBlock>(&body)) return set->command_placement || set->spawner || set->program || set->trial || set->treasure || set->hive || set->heart || set->editor;
    if (const auto* click = contracts::get_if<ContainerClick>(&body)) return click->cart.value || click->bundle_index != -1;
    if (const auto* drop = contracts::get_if<DropItem>(&body)) return drop->bundle_index != -1;
    if (const auto* eat = contracts::get_if<ConsumeItem>(&body)) return eat->resolved;
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&body)) return set->extra || set->ender || set->guarded || set->read;
    if (const auto* item = contracts::get_if<PlayerUseItem>(&body)) return item->trace_view || item->fish_bucket || item->extra || item->guard;
    if (const auto* use = contracts::get_if<PlayerUse>(&body)) return use->restricted() || use->cart_item != CartItem::standard || use->cooling || use->wear_stream.has_value();
    if (const auto* mine = contracts::get_if<PlayerBreak>(&body)) return mine->wear_stream.has_value();
    if (contracts::holds_alternative<CommandStorage>(body)) return true;
    if (const auto* summon = contracts::get_if<SummonEntity>(&body)) return summon->projectile.has_value() || summon->crystal.has_value() || summon->cart.has_value() || summon->dragon.has_value() || summon->ominous_item.has_value() || summon->boat.has_value() || summon->fangs.has_value() || summon->hanging.has_value() || summon->exhibit.has_value() || summon->eye.has_value();
    if (contracts::holds_alternative<SpawnZombie>(body) || contracts::holds_alternative<SpawnSkeleton>(body)) return true;
    if (contracts::holds_alternative<SpawnResident>(body) || contracts::holds_alternative<PlayerVisit>(body) ||
        contracts::holds_alternative<PlayerMerchant>(body)) return true;
    if (contracts::holds_alternative<SpawnFish>(body)) return true;
    if (contracts::holds_alternative<SpawnSpider>(body)) return true;
    if (contracts::holds_alternative<SpawnGroundMob>(body)) return true;
    if (contracts::holds_alternative<SpawnCreeper>(body) || contracts::holds_alternative<PlayerIgniteCreeper>(body)) return true;
    if (contracts::holds_alternative<ScoreMutation>(body) || contracts::holds_alternative<BossMutation>(body)) return true;
    return contracts::holds_alternative<SpawnAnimal>(body) || contracts::holds_alternative<PlayerUseAnimal>(body) ||
           contracts::holds_alternative<PlayerFeedAnimal>(body);
}

[[nodiscard]] inline bool valid_player_extension(const CommandBody& body, DimensionId dimension) noexcept {
    if (const auto* placement = contracts::get_if<StoredPlacement>(&body)) return placement->valid(dimension);
    if (const auto* mode = contracts::get_if<SetDefaultGameMode>(&body))
        return dimension == DimensionId::overworld && mode->mode <= 3;
    if (const auto* storage = contracts::get_if<CommandStorage>(&body))
        return dimension == DimensionId::overworld && storage->valid();
    if (const auto* bar = contracts::get_if<BossMutation>(&body))
        return dimension == DimensionId::overworld && bar->valid();
    if (const auto* score = contracts::get_if<ScoreMutation>(&body))
        return dimension == DimensionId::overworld && score->valid();
    const bool level = valid_dimension(static_cast<std::uint8_t>(dimension));
    if (const auto* update = contracts::get_if<KnowRecipes>(&body); update && update->journal)
        return level && update->player != PlayerKey{};
    if (const auto* grant = contracts::get_if<LootGrant>(&body)) return level && grant->valid();
    if (const auto* move = contracts::get_if<PlayerTransport>(&body)) return level && move->valid();
    if (const auto* home = contracts::get_if<SetWorldSpawn>(&body))
        return dimension == DimensionId::overworld && home->valid();
    if (const auto* border = contracts::get_if<WorldBorderChange>(&body))
        return dimension == DimensionId::overworld && border->valid();
    if (const auto* pick = contracts::get_if<PlayerPick>(&body)) return level && pick->valid();
    if (const auto* setting = contracts::get_if<SetCommandBlocks>(&body))
        return dimension == DimensionId::overworld && (setting->enabled || !setting->force_modes);
    if (const auto* host = contracts::get_if<SetHostRules>(&body))
        return dimension == DimensionId::overworld && host->rules.valid();
    if (const auto* binding = contracts::get_if<BindPlayerName>(&body)) return level && binding->valid();
    if (const auto* edit = contracts::get_if<EditCommandBlock>(&body)) return level && edit->valid();
    if (const auto* edit = contracts::get_if<ChangeBlockData>(&body)) return level && edit->valid();
    if (const auto* edit = contracts::get_if<WaypointChange>(&body)) return level && edit->valid();
    if (const auto* edit = contracts::get_if<EditEditor>(&body)) return level && edit->valid();
    if (const auto* sign = contracts::get_if<PlayerSignUpdate>(&body)) return level && sign->valid();
    if (const auto* horn = contracts::get_if<PlayerHorn>(&body)) return level && horn->valid();
    if (const auto* stat = contracts::get_if<PlayerStatistic>(&body)) return level && stat->valid();
    if (const auto* hit = contracts::get_if<PlayerHitBlock>(&body)) return level && hit->valid();
    if (const auto* loot = contracts::get_if<ResolveLoot>(&body))
        return level && within_border(loot->pos) && loot->expected_seed != 0;
    if (const auto* item = contracts::get_if<InsertItem>(&body); item && item->read && !item->replace) return false;
    if (const auto* item = contracts::get_if<InsertItem>(&body); item && item->replace) {
        // One addressed block, even when two halves share a menu.
        return level && within_border(item->pos) && item->slot < 27 && (!item->read || valid_read(*item->read)) &&
               (item->stack.empty() ? item->stack == ItemStack{} : item->stack.count <= max_stack_size);
    }
    if (const auto* give = contracts::get_if<PlayerGive>(&body))
        return level && give->player != PlayerKey{} && give->unit.item && give->unit.count == 1 &&
               give->count && give->count <= 100 * max_stack_size;
    if (const auto* hit = contracts::get_if<PlayerAttackAnimal>(&body))
        return level && hit->player != PlayerKey{} && hit->target.value && hit->target.value != UINT64_MAX && hit->charge_ticks >= 0 && hit->dragon_part <= 8;
    if (const auto* shield = contracts::get_if<PlayerShield>(&body))
        return level && shield->player != PlayerKey{} && shield->slot >= hotbar_first && shield->slot <= offhand_slot;
    const auto throw_vector = [](Vec3 position, Vec3 velocity) {
        return within_border(position) && position.y >= -4096 && position.y <= 4098 &&
               std::abs(velocity.x) <= 1.0 && std::abs(velocity.y) <= 1.0 && std::abs(velocity.z) <= 1.0;
    };
    if (const auto* close = contracts::get_if<CloseContainer>(&body); close && close->cart.value)
        return level && close->player != PlayerKey{} && close->cart.value != UINT64_MAX &&
               !close->container && !close->drop && throw_vector(close->drop_position, close->drop_velocity);
    if (const auto* click = contracts::get_if<ContainerClick>(&body); click && click->cart.value) {
        const bool selection = click->mode == 0 && click->button == 1 && click->slot >= 0 &&
                               click->bundle_index >= 0 && click->bundle_index < 256;
        return level && click->player != PlayerKey{} && click->cart.value != UINT64_MAX && !click->container &&
               click->mode <= 6 && (click->slot == -999 || (click->slot >= 0 && click->slot < 63)) &&
               (click->bundle_index == -1 || selection) && throw_vector(click->drop_position, click->drop_velocity);
    }
    if (const auto* click = contracts::get_if<ContainerClick>(&body); click && click->bundle_index != -1)
        return level && click->player != PlayerKey{} && click->mode == 0 && click->button == 1 &&
               click->bundle_index >= 0 && click->bundle_index < 256 && click->slot >= 0 &&
               (click->container ? within_border(*click->container) && click->slot < 90 : click->slot < player_slots) &&
               throw_vector(click->drop_position, click->drop_velocity);
    if (const auto* drop = contracts::get_if<DropItem>(&body); drop && drop->bundle_index != -1)
        return level && drop->player != PlayerKey{} && drop->whole_stack &&
               drop->slot >= hotbar_first && drop->slot <= offhand_slot &&
               drop->bundle_index >= 0 && drop->bundle_index < 256 && throw_vector(drop->position, drop->velocity);
    if (const auto* eat = contracts::get_if<ConsumeItem>(&body); eat && eat->resolved) {
        const auto protocol = eat->stack.components.protocol();
        return level && !eat->with_components && eat->player != PlayerKey{} &&
               eat->slot >= hotbar_first && eat->slot <= offhand_slot && !eat->stack.empty() &&
               eat->stack.count <= max_stack_size && (protocol == 769 || protocol == 772) &&
               within_border(eat->eye) && eat->eye.y >= -4096 && eat->eye.y <= 4098;
    }
    const auto aimed = [level](const auto& action) {
        return level && action.player != PlayerKey{} && action.slot >= hotbar_first && action.slot <= offhand_slot &&
               std::abs(action.yaw) <= 360.0f && std::abs(action.pitch) <= 90.0f;
    };
    if (const auto* snow = contracts::get_if<PlayerSnowball>(&body)) return aimed(*snow);
    if (const auto* egg = contracts::get_if<PlayerEgg>(&body)) return aimed(*egg);
    if (const auto* bottle = contracts::get_if<PlayerBottle>(&body)) return aimed(*bottle);
    if (const auto* pearl = contracts::get_if<PlayerPearl>(&body)) return aimed(*pearl);
    if (const auto* wind = contracts::get_if<PlayerWindCharge>(&body)) return aimed(*wind);
    if (const auto* linger = contracts::get_if<PlayerLingering>(&body)) return aimed(*linger);
    if (const auto* splash = contracts::get_if<PlayerSplash>(&body)) return aimed(*splash);
    if (const auto* bow = contracts::get_if<PlayerBow>(&body)) return aimed(*bow);
    if (const auto* bow = contracts::get_if<PlayerCrossbow>(&body)) return aimed(*bow);
    if (const auto* tick = contracts::get_if<PlayerSpinTick>(&body)) return level && tick->player != PlayerKey{};
    if (const auto* tick = contracts::get_if<PlayerFrozenTick>(&body)) return level && tick->player != PlayerKey{};
    if (const auto* glide = contracts::get_if<PlayerGlide>(&body)) return level && glide->player != PlayerKey{};
    if (const auto* boost = contracts::get_if<PlayerBoost>(&body))
        return level && boost->player != PlayerKey{} && boost->slot >= hotbar_first && boost->slot <= offhand_slot;
    if (const auto* spear = contracts::get_if<PlayerTrident>(&body)) return aimed(*spear);
    if (const auto* rod = contracts::get_if<PlayerFishing>(&body)) return aimed(*rod);
    if (const auto* mode = contracts::get_if<PlayerMode>(&body); mode && mode->forced)
        return level && !mode->adventure && mode->mode <= 3 && mode->player != PlayerKey{};
    if (const auto* mode = contracts::get_if<PlayerMode>(&body); mode && mode->adventure)
        return level && mode->mode == 2 && mode->player != PlayerKey{};
    if (const auto* wake = contracts::get_if<PlayerWake>(&body))
        return dimension == DimensionId::overworld && wake->player != PlayerKey{};
    if (const auto* target = contracts::get_if<SetPlayerSpawn>(&body))
        return level && target->player != PlayerKey{} && valid_spawn_point(target->position, target->angle);
    if (const auto* key = contracts::get_if<PlayerSneak>(&body); key && !key->held)
        return level && key->player != PlayerKey{};
    if (const auto* item = contracts::get_if<SpawnItem>(&body); item && (item->command_summon || item->no_gravity)) {
        if (!item->command_summon) return false;
        // Supported launch speeds. Command text normalizes signed zeros before admission.
        const auto speed = [](double v) { return std::abs(v) <= 1.0 && (v != 0.0 || !std::signbit(v)); };
        const auto& v = item->velocity;
        return level && within_border(item->position) && speed(v.x) && speed(v.y) && speed(v.z) &&
               !item->stack.empty() && item->stack.count <= 64 && !item->stack.damage && item->stack.components.empty() &&
               item->pickup_delay <= 32767 && item->age >= -32768 && item->age <= 32767;
    }
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&body);
        set && (set->guarded || set->read) &&
        (!set->guarded || set->player == PlayerKey{} || (set->extra && set->ender) || !owned_slot(set->slot) ||
         set->ender != (set->slot >= ender_first && set->slot < ender_first + ender_slots) ||
         set->extra != (set->slot >= extra_equipment_first) || (set->stack.empty() && set->stack != ItemStack{}) ||
         (set->read && !valid_read(*set->read)))) return false;
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&body); set && set->ender) {
        return level && !set->extra && set->player != PlayerKey{} && set->slot >= ender_first &&
               set->slot < ender_first + ender_slots && (!set->stack.empty() || set->stack == ItemStack{});
    }
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&body); set && set->extra) {
        const auto& s = set->stack;
        return level && set->player != PlayerKey{} && set->slot >= extra_equipment_first &&
               set->slot < extra_equipment_first + extra_equipment_slots &&
               (s.empty() ? s == ItemStack{} : s.components.empty() || s.components.protocol() == 772);
    }
    if (const auto* use = contracts::get_if<PlayerUseItem>(&body); use && (use->trace_view || use->fish_bucket || use->extra || use->guard)) {
        if (!use->trace_view || (use->fish_bucket && use->extra)) return false;
        if (use->guard && (use->extra || use->guard->radius <= 0 || dimension != DimensionId::overworld)) return false;
        // Admitted feet are within +/-4096 and the eye is less than two blocks higher.
        return level && use->player != PlayerKey{} && use->slot >= hotbar_first && use->slot <= offhand_slot &&
               within_border(use->eye) && use->eye.y >= -4096 && use->eye.y <= 4098 &&
               std::abs(use->yaw) <= 360.0f && std::abs(use->pitch) <= 90.0f &&
               use->reach == (use->survival ? 4.5 : 5.0) && !use->hit;
    }
    const auto valid_target = [level](const auto& c) {
        return level && c.player != PlayerKey{} && c.target.value && c.target.value != UINT64_MAX && c.hand <= 1;
    };
    if (const auto* use = contracts::get_if<PlayerVisit>(&body)) return valid_target(*use);
    if (const auto* use = contracts::get_if<PlayerMerchant>(&body)) return level && use->valid();
    if (const auto* mob = contracts::get_if<SpawnResident>(&body)) return level && mob->valid();
    if (const auto* use = contracts::get_if<PlayerUseAnimal>(&body)) {
        if (use->knot)
            return level && use->player != PlayerKey{} && use->target == EntityId{} && use->hand <= 1 &&
                   use->inspect_hand && !use->hit_height && within_border(*use->knot) &&
                   (!use->punch_knot || (!use->hand && !use->sneaking && !use->click_fence));
        return !use->punch_knot && !use->click_fence && valid_target(*use) && ((!use->sneaking && !use->hit_height) || use->inspect_hand) &&
               (!use->hit_height || std::isfinite(*use->hit_height));
    }
    if (const auto* feed = contracts::get_if<PlayerFeedAnimal>(&body)) return valid_target(*feed);
    if (const auto* ride = contracts::get_if<PlayerBoat>(&body)) return level && ride->valid();
    if (const auto* ride = contracts::get_if<PlayerMount>(&body)) return level && ride->valid();
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->eye)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && summon->fire >= INT16_MIN && summon->fire <= INT16_MAX &&
               !summon->value && summon->count == 1 && !summon->age && !summon->dragon &&
               !summon->crystal && !summon->projectile && !summon->cart && !summon->ominous_item &&
               !summon->boat && !summon->fangs && !summon->hanging && !summon->exhibit &&
               summon->type == "minecraft:eye_of_ender" && summon->eye->valid();
    if (const auto* s = contracts::get_if<SummonEntity>(&body); s && s->exhibit) {
        const auto t = exhibit_type(s->type);
        return level && t && s->type == exhibit_types[std::to_underlying(*t)] &&
               within_border(s->position) && finite(s->velocity) && s->fuse == 80 &&
               s->fire >= INT16_MIN && s->fire <= INT16_MAX && !s->value && s->count == 1 &&
               !s->age && !s->dragon && !s->crystal && !s->projectile && !s->cart && !s->boat &&
               !s->ominous_item && !s->fangs && !s->hanging && s->exhibit->object.valid(*t) &&
               valid_projectile_tags(s->exhibit->tags);
    }
    if (const auto* s = contracts::get_if<SummonEntity>(&body); s && s->hanging) {
        const auto& wall = *s->hanging;
        const bool art = s->type == "minecraft:painting";
        return level && within_border(s->position) && s->velocity == Vec3{} &&
               s->fuse == 80 && s->fire >= INT16_MIN && s->fire <= INT16_MAX && !s->value && s->count == 1 &&
               !s->age && !s->dragon && !s->crystal && !s->projectile && !s->cart && !s->boat &&
               !s->ominous_item && !s->fangs && (art || s->type == "minecraft:item_frame" ||
               s->type == "minecraft:glow_item_frame") && wall.object.valid(art) &&
               within_border(wall.object.center(art)) && valid_projectile_tags(wall.tags);
    }
    if (const auto* s = contracts::get_if<SummonEntity>(&body); s && s->fangs)
        return level && within_border(s->position) && std::abs(s->velocity.x) <= 64 &&
               std::abs(s->velocity.y) <= 64 && std::abs(s->velocity.z) <= 64 &&
               s->fuse == 80 && s->fire >= INT16_MIN && s->fire <= INT16_MAX && !s->value &&
               s->count == 1 && !s->age && !s->dragon && !s->crystal && !s->projectile &&
               !s->cart && !s->boat && !s->ominous_item && s->type == "minecraft:evoker_fangs" && s->fangs->valid();
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->boat)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && !summon->fire && !summon->value && summon->count == 1 && !summon->age &&
               !summon->dragon && !summon->crystal && !summon->projectile && !summon->cart &&
               !summon->ominous_item && summon->boat->valid(summon->type);
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->ominous_item)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && summon->fire >= INT16_MIN && summon->fire <= INT16_MAX &&
               !summon->value && summon->count == 1 && !summon->age && !summon->dragon &&
               !summon->crystal && !summon->projectile && !summon->cart &&
               summon->type == "minecraft:ominous_item_spawner" && summon->ominous_item->valid();
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->dragon)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && !summon->fire && !summon->value && summon->count == 1 && !summon->age &&
               !summon->crystal && !summon->projectile && !summon->cart &&
               summon->type == "minecraft:ender_dragon" && summon->dragon->valid();
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->cart)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && !summon->fire && !summon->value && summon->count == 1 && !summon->age &&
               !summon->crystal && !summon->projectile && summon->cart->valid(summon->type);
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->crystal)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && !summon->fire && !summon->value && summon->count == 1 && !summon->age &&
               !summon->projectile && summon->type == "minecraft:end_crystal" && summon->crystal->valid();
    if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && summon->projectile)
        return level && within_border(summon->position) && std::abs(summon->velocity.x) <= 64 &&
               std::abs(summon->velocity.y) <= 64 && std::abs(summon->velocity.z) <= 64 &&
               summon->fuse == 80 && !summon->fire && !summon->value && summon->count == 1 && !summon->age &&
               summon->projectile->valid(summon->type);
    if (const auto* z = contracts::get_if<SpawnZombie>(&body)) return level && z->valid();
    if (const auto* s = contracts::get_if<SpawnSkeleton>(&body)) return level && s->valid();
    if (const auto* f = contracts::get_if<SpawnFish>(&body)) return level && f->valid();
    if (const auto* c = contracts::get_if<SpawnSpider>(&body)) return level && c->valid();
    if (const auto* c = contracts::get_if<SpawnGroundMob>(&body)) return level && c->valid();
    if (const auto* c = contracts::get_if<SpawnCreeper>(&body)) return level && c->valid();
    if (const auto* cart = contracts::get_if<PlayerCart>(&body))
        return valid_target(*cart) && (cart->attack ? !cart->stoke && !cart->hand && cart->charge_ticks >= 0 :
                                                      !cart->charge_ticks);
    if (const auto* use = contracts::get_if<PlayerIgniteCreeper>(&body)) return valid_target(*use);
    if (const auto* animal = contracts::get_if<SpawnAnimal>(&body)) {
        if (animal->pig) {
            const auto& p = *animal->pig;
            if (animal->natural || animal->species != AnimalSpecies::pig ||
                (!p.saddled && !p.silent && !p.fixed_gravity && !p.drop) ||
                (!p.saddled && !p.components.empty()) || !(p.drop >= 0 && p.drop <= 2) ||
                std::signbit(p.drop) || (p.fixed_gravity && (animal->mobile_livestock || animal->controlled_livestock)))
                return false;
        }
        if (animal->natural) {
            const auto species = animal->species;
            return dimension == DimensionId::overworld && within_border(animal->position) &&
                   (species == AnimalSpecies::cow || species == AnimalSpecies::pig || species == AnimalSpecies::chicken) &&
                   !animal->age && !animal->in_love && !animal->egg_lay_time && !animal->wool_color &&
                   animal->variant == AnimalVariant::temperate && !animal->mobile_cow && !animal->mobile_livestock &&
                   !animal->controlled_cow && !animal->controlled_livestock;
        }
        if (animal->variant > AnimalVariant::cold ||
            (animal->variant != AnimalVariant::temperate && animal->species == AnimalSpecies::sheep)) return false;
        if (!level || !valid_animal(animal->species, animal->egg_lay_time.has_value()) ||
            !within_border(animal->position)) return false;
        if (animal->wool_color && (animal->species != AnimalSpecies::sheep || animal->wool_color > 15))
            return false;
        if (animal->species == AnimalSpecies::pig && dimension != DimensionId::overworld) return false;
        const auto modes = animal->controlled_cow + animal->mobile_cow + animal->controlled_livestock + animal->mobile_livestock;
        if (modes == 0) return true;
        const bool flock = animal->species != AnimalSpecies::cow;
        return modes == 1 && flock == (animal->controlled_livestock || animal->mobile_livestock) && dimension == DimensionId::overworld &&
               animal->age >= 0 && animal->in_love >= 0 && (!animal->age || !animal->in_love);
    }
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && use->cart_item != CartItem::standard &&
        (!use->cart_only || use->cart_item > CartItem::command)) return false;
    if (const auto* use = contracts::get_if<PlayerUse>(&body); use && (use->wear_stream || use->cooling || use->restricted() || use->scaffold_inside || use->barred)) {
        if (use->barred && (use->restricted() || (use->spared && use->wear_stream))) return false;
        if (use->scaffold_inside && !use->scaffold_only) return false;
        if (use->launch_only + use->jukebox_only + use->flower_pot_only + use->tripwire_only +
            use->brush_only + use->decorated_pot_only + use->sponge_only + use->ring_bell_only + use->mount_bell_only +
            use->cook_only + use->place_campfire_only + use->scaffold_only +
            use->sign_only + use->place_sign_only + use->cart_only + use->trial_egg_only +
            use->vault_key_only + (use->place_item != 0) > 1) return false;
        if ((use->cooling || use->restricted()) &&
            (use->player == PlayerKey{} || use->slot < hotbar_first || use->slot > offhand_slot))
            return false;
        const auto inside = [](float v) { return v >= 0.0f && v <= 1.0f; };
        return level && (!use->spared || use->barred) && use->face <= Direction::east && use->look <= Direction::east &&
               use->horizontal <= Direction::east && is_horizontal(use->horizontal) && use->reach <= 3 && use->free <= 3 &&
               inside(use->cursor_x) && inside(use->cursor_y) && inside(use->cursor_z) &&
               use->yaw >= -360.0f && use->yaw <= 360.0f;
    }
    if (const auto* mine = contracts::get_if<PlayerBreak>(&body); mine && mine->wear_stream)
        return level && !mine->spared;
    if (const auto* set = contracts::get_if<SetBlock>(&body)) {
        if (set->editor) return level && set->command_placement && !set->spawner && !set->program && !set->trial &&
            !set->treasure && !set->hive && !set->heart && !set->plan && set->editor.valid();
        if (set->plan) return level && set->command_placement && set->spawner && set->spawner->valid() && !set->program &&
            !set->trial && !set->treasure && !set->hive && !set->heart && set->plan->valid();
        if (set->heart) return level && set->command_placement && !set->spawner && !set->program &&
            !set->trial && !set->treasure && !set->hive && set->heart->portable();
        if (set->hive) return level && set->command_placement && !set->spawner && !set->program &&
            !set->trial && !set->treasure && set->hive->valid();
        if (set->treasure) return level && set->command_placement && !set->spawner && !set->program &&
            !set->trial && !set->treasure->strokes && set->treasure->valid();
        if (set->trial) return level && set->command_placement && !set->spawner && !set->program && set->trial.valid();
        if (set->program) return level && set->command_placement && !set->spawner && set->program->valid();
        if (set->spawner) return level && set->command_placement && set->spawner->valid();
        if (set->command_placement) return level;
    }
    return true;
}

// Check the whole batch before the first identity reservation, clock
// update or write. Decoding bytes alone does not select a rule set.
[[nodiscard]] inline bool supports_extension(const Command& command, std::string_view rules,
                                             std::string_view bundle_id = {}) noexcept {
    if (const auto* mode = contracts::get_if<PlayerMode>(&command.body); mode && (mode->adventure || mode->forced) && rules != portal_rules)
        return false;
    if (const auto* update = contracts::get_if<KnowRecipes>(&command.body); update && update->journal && rules != portal_rules)
        return false;
    if (contracts::holds_alternative<LootGrant>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerSignUpdate>(command.body) && rules != portal_rules) return false;
    if (const auto* close = contracts::get_if<CloseContainer>(&command.body); close && close->cart.value && rules != portal_rules)
        return false;
    if (contracts::holds_alternative<PlayerCart>(command.body) && rules != portal_rules) return false;
    if ((contracts::holds_alternative<PlayerBoat>(command.body) || contracts::holds_alternative<PlayerMount>(command.body)) &&
        rules != portal_rules) return false;
    if (contracts::holds_alternative<BindPlayerName>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<ChangeBlockData>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<EditEditor>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<WaypointChange>(command.body) && (rules != portal_rules || (!bundle_id.empty() && bundle_id != "java-1.21.8"))) return false;
    if (contracts::holds_alternative<PlayerTransport>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<SetWorldSpawn>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<SetHostRules>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<WorldBorderChange>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerPick>(command.body) && rules != portal_rules) return false;
    if ((contracts::holds_alternative<SetCommandBlocks>(command.body) || contracts::holds_alternative<EditCommandBlock>(command.body))
        && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerHorn>(command.body) && rules != portal_rules) return false;
    if ((contracts::holds_alternative<PlayerStatistic>(command.body) || contracts::holds_alternative<PlayerHitBlock>(command.body)) &&
        rules != portal_rules) return false;
    if (contracts::holds_alternative<ResolveLoot>(command.body) && rules != portal_rules) return false;
    if (const auto* item = contracts::get_if<InsertItem>(&command.body); item && item->replace && rules != portal_rules)
        return false;
    const auto cage_protocol = bundle_id == "java-1.21.8" || bundle_id.empty() ? 772 : 769;
    if (const auto* set = contracts::get_if<SetBlock>(&command.body); set && (set->spawner || set->program || set->trial || set->treasure || set->hive || set->heart || set->editor)) {
        if (rules != portal_rules) return false;
        if (set->spawner && !set->spawner->fits(cage_protocol)) return false;
        if (set->plan && !set->plan->fits(cage_protocol)) return false;
        if (set->treasure && !bundle_id.empty() &&
            ((bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") ||
             !set->treasure->valid(bundle_id == "java-1.21.4" ? 769 : 772))) return false;
        if (set->trial && !bundle_id.empty()) {
            if (bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
            if (!set->trial.valid(bundle_id == "java-1.21.4" ? 769 : 772)) return false;
        }
    }
    if ((contracts::holds_alternative<PlayerGive>(command.body) || contracts::holds_alternative<PlayerAttackAnimal>(command.body)) &&
        rules != portal_rules) return false;
    if (const auto* click = contracts::get_if<ContainerClick>(&command.body); click && (click->cart.value || click->bundle_index != -1) && rules != portal_rules)
        return false;
    if (const auto* drop = contracts::get_if<DropItem>(&command.body); drop && drop->bundle_index != -1 && rules != portal_rules)
        return false;
    if (const auto* eat = contracts::get_if<ConsumeItem>(&command.body); eat && eat->resolved) {
        if (rules != portal_rules) return false;
        const auto version = eat->stack.components.protocol() == 769 ? "java-1.21.4" : "java-1.21.8";
        if (!bundle_id.empty() && bundle_id != version) return false;
    }
    if (contracts::holds_alternative<PlayerShield>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerPearl>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerWindCharge>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerLingering>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerSplash>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerBottle>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerEgg>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerSnowball>(command.body) && rules != portal_rules) return false;
    if ((contracts::holds_alternative<PlayerBow>(command.body) || contracts::holds_alternative<PlayerCrossbow>(command.body) ||
         contracts::holds_alternative<PlayerTrident>(command.body) || contracts::holds_alternative<PlayerSpinTick>(command.body) ||
         contracts::holds_alternative<PlayerFrozenTick>(command.body) || contracts::holds_alternative<PlayerGlide>(command.body) ||
         contracts::holds_alternative<PlayerBoost>(command.body) || contracts::holds_alternative<PlayerFishing>(command.body)) &&
        rules != portal_rules) return false;
    if (const auto* use = contracts::get_if<PlayerUse>(&command.body); use && (use->cooling || use->restricted()) && rules != portal_rules)
        return false;
    if (contracts::holds_alternative<SetDefaultGameMode>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<PlayerWake>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<SetPlayerSpawn>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<BossMutation>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<StoredPlacement>(command.body) && rules != portal_rules) return false;
    if (const auto* op = contracts::get_if<StoredPlacement>(&command.body);
        op && op->summon && !supports_extension(op->summon.command(), rules, bundle_id)) return false;
    if (const auto* op = contracts::get_if<StoredPlacement>(&command.body);
        op && op->loot && op->loot->mine && !bundle_id.empty()) {
        const auto& patch = op->loot->mine->tool.components;
        if (!patch.empty() && bundle_id != (patch.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    if (contracts::holds_alternative<CommandStorage>(command.body) && rules != portal_rules) return false;
    if (contracts::holds_alternative<ScoreMutation>(command.body) && rules != portal_rules) return false;
    if (const auto* summon = contracts::get_if<SummonEntity>(&command.body); summon && (summon->cart || summon->boat)) {
        if (rules != portal_rules) return false;
        if (summon->cart && summon->cart->cage && !summon->cart->cage->fits(cage_protocol)) return false;
        const auto matches = [&](const ComponentPatch& patch) {
            return patch.empty() || bundle_id.empty() ||
                   bundle_id == (patch.protocol() == 769 ? "java-1.21.4" : "java-1.21.8");
        };
        if (!matches(summon->cart ? summon->cart->name : summon->boat->name)) return false;
        const auto& slots = summon->cart ? summon->cart->slots : summon->boat->slots;
        for (const auto& slot : slots) if (!matches(slot.components)) return false;
    }
    if (const auto* summon = contracts::get_if<SummonEntity>(&command.body);
        summon && (summon->crystal || summon->dragon || summon->ominous_item || summon->fangs ||
                   summon->hanging || summon->exhibit || summon->eye) && rules != portal_rules) return false;
    if (const auto* summon = contracts::get_if<SummonEntity>(&command.body); summon && summon->projectile) {
        if (rules != portal_rules) return false;
        if (!bundle_id.empty() && ((summon->type == "minecraft:potion" && bundle_id != "java-1.21.4") ||
                                   ((summon->type == "minecraft:splash_potion" ||
                                     summon->type == "minecraft:lingering_potion") && bundle_id != "java-1.21.8")))
            return false;
        const auto matches = [&](const ComponentPatch& patch) {
            return patch.empty() || bundle_id.empty() ||
                   bundle_id == (patch.protocol() == 769 ? "java-1.21.4" : "java-1.21.8");
        };
        if (!matches(summon->projectile->item.components)) return false;
        if (summon->projectile->directional && !bundle_id.empty() &&
            bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
        if (const auto& flight = summon->projectile->flight) {
            if (!matches(flight->weapon.components)) return false;
            if (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
            if (bundle_id == "java-1.21.8" && flight->fire < 0) return false;
        }
    }
    if (const auto* use = contracts::get_if<PlayerUseAnimal>(&command.body);
        use && (use->sneaking || use->hit_height || use->knot) && rules != portal_rules) return false;
    if ((contracts::holds_alternative<PlayerVisit>(command.body) || contracts::holds_alternative<PlayerMerchant>(command.body)) &&
        rules != portal_rules) return false;
    if (const auto* resident = contracts::get_if<SpawnResident>(&command.body)) {
        if (rules != portal_rules || (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8"))
            return false;
        const auto fits = [&](const ComponentPatch& components) {
            return components.empty() || bundle_id.empty() ||
                   bundle_id == (components.protocol() == 769 ? "java-1.21.4" : "java-1.21.8");
        };
        if (!fits(resident->name)) return false;
        for (const auto& s : resident->history.inventory) if (!fits(s.components)) return false;
        for (const auto& row : resident->profile.offers)
            if (!fits(row.buy.components) || !fits(row.sell.components) || !fits(row.second.components)) return false;
    }
    if (contracts::holds_alternative<PlayerIgniteCreeper>(command.body) && rules != portal_rules) return false;
    if (const auto* mob = contracts::get_if<SpawnGroundMob>(&command.body)) {
        if (rules != portal_rules) return false;
        if (mob->species == GroundSpecies::happy_ghast &&
            !bundle_id.empty() && bundle_id != "java-1.21.8") return false;
        if (mob->equipment) {
            int protocol = !bundle_id.empty() ? (bundle_id == "java-1.21.4" ? 769 : 772) : mob->name.protocol();
            const auto accepts = [&](const ItemStack& stack) {
                if (stack.components.empty()) return true;
                if (!protocol) protocol = stack.components.protocol();
                return (protocol == 769 || protocol == 772) && protocol == stack.components.protocol();
            };
            for (const auto& stack : mob->equipment->gear) if (!accepts(stack)) return false;
            for (const auto& stack : mob->equipment->inventory) if (!accepts(stack)) return false;
        }
        if (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
        if (!mob->name.empty() && !bundle_id.empty() &&
            bundle_id != (mob->name.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    if (const auto* mob = contracts::get_if<SpawnSpider>(&command.body)) {
        if (rules != portal_rules) return false;
        if (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
        if (!mob->name.empty() && !bundle_id.empty() &&
            bundle_id != (mob->name.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    if (const auto* mob = contracts::get_if<SpawnCreeper>(&command.body)) {
        if (rules != portal_rules) return false;
        if (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
        if (!mob->name.empty() && !bundle_id.empty() &&
            bundle_id != (mob->name.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    if (const auto* fish = contracts::get_if<SpawnFish>(&command.body)) {
        if (rules != portal_rules) return false;
        if (!bundle_id.empty() && bundle_id != "java-1.21.4" && bundle_id != "java-1.21.8") return false;
        if (bundle_id == "java-1.21.8" && fish->species == FishSpecies::tropical_fish &&
            fish->variant != normalized_tropical_variant(fish->variant)) return false;
        if (!fish->name.empty() && !bundle_id.empty() &&
            bundle_id != (fish->name.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    const bool extra_slots = rules == portal_rules && (bundle_id.empty() || bundle_id == "java-1.21.8");
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&command.body); set && set->guarded && rules != portal_rules) return false;
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&command.body); set && set->extra && !extra_slots) return false;
    if (const auto* set = contracts::get_if<SetPlayerSlot>(&command.body); set && set->ender) {
        if (rules != portal_rules) return false;
        if (!set->stack.components.empty() && !bundle_id.empty() &&
            bundle_id != (set->stack.components.protocol() == 769 ? "java-1.21.4" : "java-1.21.8")) return false;
    }
    if (const auto* item = contracts::get_if<PlayerUseItem>(&command.body); item &&
        (((item->fish_bucket || item->guard) && rules != portal_rules) || (item->extra && !extra_slots))) return false;
    const auto check_undead = [&](const auto& body) {
        if (rules != portal_rules) return false;
        if (!bundle_id.empty()) {
            for (const auto& stack : body.equipment) {
                if (stack.components.empty()) continue;
                const auto release = stack.components.protocol() == 769 ? "java-1.21.4" : "java-1.21.8";
                if (bundle_id != release) return false;
            }
        }
        return true;
    };
    if (const auto* z = contracts::get_if<SpawnZombie>(&command.body); z && !check_undead(*z)) return false;
    if (const auto* s = contracts::get_if<SpawnSkeleton>(&command.body); s && !check_undead(*s)) return false;
    if (const auto* animal = contracts::get_if<SpawnAnimal>(&command.body)) {
        if (animal->natural && rules != portal_rules) return false;
        if (animal->pig) {
            const auto& gear = *animal->pig;
            if ((gear.drop || !gear.components.empty()) && bundle_id != "java-1.21.8") return false;
            if (!gear.components.empty() && gear.components.protocol() != 772) return false;
        }
        if (animal->variant != AnimalVariant::temperate &&
            (rules != portal_rules || bundle_id != "java-1.21.8")) return false;
        if (animal->wool_color && rules != portal_rules) return false;
        if (animal->species == AnimalSpecies::pig && rules != portal_rules) return false;
        if ((animal->mobile_cow || animal->controlled_cow || animal->controlled_livestock ||
             animal->mobile_livestock) && rules != portal_rules)
            return false;
    }
    if (const auto* item = contracts::get_if<SpawnItem>(&command.body); item && item->no_gravity && rules != portal_rules)
        return false;
    return !player_extension(command.body) ||
           (has_player_rules(rules) && valid_player_extension(command.body, command.dimension));
}

[[nodiscard]] inline bool supports_extensions(const std::vector<Command>& commands, std::string_view rules,
                                              std::string_view bundle_id = {}) noexcept {
    return std::ranges::all_of(commands, [=](const Command& c) { return supports_extension(c, rules, bundle_id); });
}

// Single-owner (coordinator) queue. Cancellation succeeds only before the
// command is drained into a tick.
class CommandQueue {
public:
    // `first_admission` continues the numbering of an earlier run, so that
    // admissions stay strictly increasing across restarts.
    explicit CommandQueue(std::size_t capacity = 65536, std::uint64_t first_admission = 1)
        : capacity_(capacity), next_(first_admission) {}
    Result<std::uint64_t> admit(CommandBody body, DimensionId dimension = DimensionId::overworld) {
        if (!valid_player_extension(body, dimension)) return std::unexpected(ErrorCode::invalid_argument);
        if (pending_.size() >= capacity_) return std::unexpected(ErrorCode::capacity_exceeded);
        // Records store a game rule's name in at most 64 letters.
        if (const auto* rule = contracts::get_if<SetGameRule>(&body);
            rule && (rule->name.empty() || rule->name.size() > max_game_rule_name
                     || !std::ranges::all_of(rule->name, [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); })))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* day = contracts::get_if<SetDayTime>(&body); day && day->time < 0) return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* know = contracts::get_if<KnowRecipes>(&body); know && know->recipes.size() > max_known_recipes)
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* edit = contracts::get_if<EditBook>(&body);
            edit && (edit->pages.size() > max_book_pages || edit->author.size() > max_author_bytes
                     || std::ranges::any_of(edit->pages, [](const std::string& p) { return p.size() > 3 * max_page_units; })
                     || (edit->title && edit->title->size() > 3 * max_title_units)))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* set = contracts::get_if<SetDifficulty>(&body); set && set->difficulty > max_difficulty)
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* summon = contracts::get_if<SummonEntity>(&body); summon && !valid_entity_type(summon->type))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* beacon = contracts::get_if<SetBeacon>(&body);
            beacon && std::ranges::any_of(std::array{beacon->primary, beacon->secondary},
                                          [](std::optional<std::int32_t> e) { return e && (*e < 0 || *e > max_beacon_effect); }))
            return std::unexpected(ErrorCode::invalid_argument);
        if (const auto* weather = contracts::get_if<SetWeather>(&body);
            weather && (static_cast<std::uint8_t>(weather->kind) >= weather_kind_count || weather->duration < 0))
            return std::unexpected(ErrorCode::invalid_argument);
        if (next_ == UINT64_MAX) return std::unexpected(ErrorCode::counter_overflow);
        const auto id = next_++;
        pending_.emplace(id, std::pair{std::move(body), dimension});
        return id;
    }
    bool cancel(std::uint64_t admission) { return pending_.erase(admission) == 1; }
    [[nodiscard]] std::size_t size() const noexcept { return pending_.size(); }
    [[nodiscard]] std::uint64_t next_admission() const noexcept { return next_; }
    // Availability for a single-owner batch. Does not validate command
    // bodies, reserve slots, or make cancelled admission IDs reusable.
    [[nodiscard]] bool can_admit(std::size_t count) const noexcept {
        return count <= capacity_ - pending_.size() && count <= UINT64_MAX - next_;
    }
    // Read in admission order without draining. The predicate must not
    // mutate this single-owner queue during traversal.
    template<class Predicate>
    [[nodiscard]] bool all_pending(Predicate&& accept) const {
        for (const auto& [id, entry] : pending_)
            if (!accept(id, entry.first, entry.second)) return false;
        return true;
    }
    // Reads what has been admitted from `first` on, in the same order.
    template<class Visit>
    void visit_from(std::uint64_t first, Visit&& visit) const {
        for (auto it = pending_.lower_bound(first); it != pending_.end(); ++it)
            visit(it->first, it->second.first, it->second.second);
    }
    std::vector<Command> drain() {
        std::vector<Command> out;
        out.reserve(pending_.size());
        for (auto& [id, entry] : pending_) out.push_back({id, std::move(entry.first), entry.second});
        pending_.clear();
        return out;
    }

private:
    std::size_t capacity_;
    std::uint64_t next_;
    std::map<std::uint64_t, std::pair<CommandBody, DimensionId>> pending_;
};

} // namespace circuit::contracts
