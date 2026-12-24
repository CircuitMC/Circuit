// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_equipped.hpp"
#include "anvil_living_fields.hpp"
#include "anvil_player_items.hpp"

namespace circuit::server::anvil::players {
inline constexpr std::array shoulder_names{"ShoulderEntityLeft", "ShoulderEntityRight"};

inline equipped::Stacks shoulder_items(const Items& items) {
    equipped::Stacks stacks;
    stacks.load = [&](const equipped::Tag& t) -> std::optional<contracts::ItemStack> {
        if (items.load) if (auto item = items.load(t)) return *item;
        return {};
    };
    stacks.save = [&](const contracts::ItemStack& item) -> std::optional<equipped::Tag> {
        if (items.save) if (auto tag = items.save(item)) return *tag;
        return {};
    };
    return stacks;
}

inline bool read_shoulders(gameplay::PlayerInventory& player, const equipped::Tag& root,
                           const contracts::VersionBundle& bundle, const Items& items) {
    using protocol::nbt::TagType;
    if (!player.avatar || !bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
    const auto stacks = shoulder_items(items);
    for (unsigned side = 0; side < 2; ++side) {
        const auto* tag = root.find(shoulder_names[side]);
        if (!tag) continue;
        if (tag->type() != TagType::compound) return false;
        if (tag->keys().empty()) continue;
        const auto* id = tag->find("id");
        const auto* uuid = tag->find("UUID");
        const auto pos = living_nbt::coordinates(tag->find("Pos"));
        if (!id || id->type() != TagType::string || id->text() != "minecraft:parrot" ||
            !uuid || uuid->type() != TagType::int_array || uuid->array().size() != 4 ||
            !pos || !contracts::within_border(*pos)) return false;
        const auto half = [&](unsigned i) {
            return (static_cast<std::uint64_t>(uuid->array()[i]) << 32) |
                   static_cast<std::uint32_t>(uuid->array()[i+1]);
        };
        std::string_view cause;
        auto bird = equipped::read(*tag, gameplay::EntityKind::parrot, {half(0), half(2)},
            {player.shoulders.size() + 1}, contracts::chunk_of(contracts::block_of(*pos)),
            bundle, player.avatar->dimension, stacks, cause);
        if (!bird) return false;
        player.shoulder_mask |= 1u << side;
        player.shoulders.push_back(std::move(*bird));
    }
    return player.valid_shoulders();
}

inline bool write_shoulders(const gameplay::PlayerInventory& player, equipped::Tag& root,
                            const contracts::VersionBundle& bundle, const Items& items) {
    if (!player.valid_shoulders()) return false;
    if (!player.shoulder_mask) return true;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
    const auto stacks = shoulder_items(items);
    for (unsigned side = 0; side < 2; ++side) {
        const auto* bird = player.on_shoulder(side != 0);
        if (!bird) continue;
        auto tag = equipped::shoulder(*bird, bundle, stacks.save);
        std::string_view reason;
        if (!tag || !equipped::read(*tag, bird->kind, bird->uuid, bird->id,
                contracts::chunk_of(contracts::block_of(bird->position)), bundle, player.avatar->dimension,
                stacks, reason)) return false;
        root.set(shoulder_names[side], std::move(*tag));
    }
    return true;
}

} // namespace circuit::server::anvil::players
