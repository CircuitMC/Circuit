// SPDX-License-Identifier: AGPL-3.0-only
#include "zombie_summon.hpp"
#include "mob_summon.hpp"
#include "../server/nested_argument.hpp"
#include <algorithm>
#include <array>
#include <type_traits>

namespace circuit::view {
using namespace contracts;

std::optional<ZombieType> zombie_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "zombie") return ZombieType::zombie;
    if (name == "husk") return ZombieType::husk;
    if (name == "drowned") return ZombieType::drowned;
    if (name == "zombified_piglin") return ZombieType::zombified_piglin;
    return {};
}

std::optional<SkeletonSpecies> skeleton_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "skeleton") return SkeletonSpecies::skeleton;
    if (name == "wither_skeleton") return SkeletonSpecies::wither_skeleton;
    if (name == "stray") return SkeletonSpecies::stray;
    if (name == "bogged") return SkeletonSpecies::bogged;
    return {};
}

namespace {
using mob_summon::flag;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// Each release uses its own equipment layout. The command
// records occupied slots in equipment order regardless of compound order.
struct Gear {
    std::array<const Tag*, 6> slots{};

    bool list(const Tag& value, std::size_t first, std::size_t count) {
        if (value.type() != TagType::list || value.element() != TagType::compound || value.items().size() != count)
            return false;
        for (std::size_t i = 0; i < count; ++i) slots[first + i] = &value.items()[i];
        return true;
    }
    bool map(const Tag& value) {
        if (value.type() != TagType::compound) return false;
        static constexpr std::array<std::string_view, 6> names{"mainhand", "offhand", "feet", "legs", "chest", "head"};
        for (std::size_t i = 0; i < value.keys().size(); ++i) {
            const auto it = std::ranges::find(names, value.keys()[i]);
            if (it == names.end()) return false;
            slots[it - names.begin()] = &value.items()[i];
        }
        return true;
    }
    bool assign(auto& result, const server::Wire& wire) const {
        const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
        if (!tables) return false;
        server::nested_argument::Components reader{*tables, wire.components(), wire.component_context()};
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto* entry = slots[i];
            if (!entry) continue;
            if (entry->type() != TagType::compound) return false;
            if (entry->keys().empty()) continue;
            auto item = reader.stack(*entry);
            if (!item) return false;
            result.slots |= static_cast<std::uint8_t>(1u << i);
            result.equipment.push_back(std::move(*item));
        }
        return true;
    }
};

template<class Actor>
bool attributes(Actor& actor, const server::Wire& wire, const Tag& data) {
    Gear gear;
    const auto valid = mob_summon::attributes(actor, data, [&](std::string_view key, const Tag& v) {
        if (key == "HandItems" && wire.protocol() == 769) {
            if (!gear.list(v, 0, 2)) return false;
        } else if (key == "ArmorItems" && wire.protocol() == 769) {
            if (!gear.list(v, 2, 4)) return false;
        } else if (key == "equipment" && wire.protocol() == 772) {
            if (!gear.map(v)) return false;
        } else if (key == "CanPickUpLoot") {
            if (!flag(v, actor.can_pick_up_loot)) return false;
        } else if constexpr (std::is_same_v<Actor, SpawnZombie>) {
            if (key == "IsBaby") {
                if (!flag(v, actor.baby)) return false;
            } else if (key == "CanBreakDoors") {
                if (!flag(v, actor.can_break_doors)) return false;
            } else return false;
        } else if (key != "sheared" || actor.species != SkeletonSpecies::bogged || !flag(v, actor.sheared)) {
            return false;
        }
        return true;
    });
    return valid && gear.assign(actor, wire);
}
} // namespace

std::expected<SpawnZombie, std::string_view> zombie_summon(
        const VersionBundle& bundle, const server::Wire& wire, ZombieType type, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal) {
    const SpawnZombie actor{.drowned = type == ZombieType::drowned,
                            .zombified_piglin = type == ZombieType::zombified_piglin,
                            .husk = type == ZombieType::husk};
    return mob_summon::parse(bundle, wire, actor, level, source, coordinates, literal, attributes<SpawnZombie>);
}

std::expected<SpawnSkeleton, std::string_view> skeleton_summon(
        const VersionBundle& bundle, const server::Wire& wire, SkeletonSpecies type, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal) {
    const SpawnSkeleton actor{.species = type, .health = skeleton_max_health(type)};
    return mob_summon::parse(bundle, wire, actor, level, source, coordinates, literal, attributes<SpawnSkeleton>);
}

} // namespace circuit::view
