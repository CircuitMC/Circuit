// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_equipped.hpp"
#include "anvil_living_fields.hpp"
#include "anvil_locator.hpp"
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

// A carried creature is saved like one in the world: its name, its locator
// settings and its portal cooldown lie beside the fields of its species.
inline std::optional<gameplay::Entity> read_perched(const equipped::Tag& tag, entity::Uuid uuid, contracts::EntityId id,
                                                    contracts::Vec3 pos, contracts::DimensionId level,
                                                    const contracts::VersionBundle& bundle, const Items& items) {
    using protocol::nbt::TagType;
    const auto stacks = shoulder_items(items);
    auto marker = locator::read(tag, bundle.protocol, false);
    if (!marker) return {};
    auto source = marker->body(tag);
    std::uint16_t wait = 0;
    if (const auto* ticks = source.find("PortalCooldown"); ticks && ticks->type() == TagType::int_ &&
        ticks->integer() > 0 && ticks->integer() <= 300) {
        wait = static_cast<std::uint16_t>(ticks->integer());
        source.set("PortalCooldown", equipped::Tag::int_(0));
    }
    const auto body = [&](const equipped::Tag& record) {
        std::string_view cause;
        return equipped::read(record, gameplay::EntityKind::parrot, uuid, id,
                              contracts::chunk_of(contracts::block_of(pos)), bundle, level, stacks, cause);
    };
    auto bird = items.load_named ? items.load_named(source, body) : body(source);
    if (!bird) return {};
    bird->gateway_wait = wait;
    if (marker->settings.active()) bird->locator.edit() = std::move(marker->settings);
    if (!bird->supports_locator(bundle)) return {};
    return bird;
}

inline bool read_shoulders(gameplay::PlayerInventory& player, const equipped::Tag& root,
                           const contracts::VersionBundle& bundle, const Items& items) {
    using protocol::nbt::TagType;
    if (!player.avatar || !bundle.rules || bundle.rules->id != contracts::portal_rules) return false;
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
        auto bird = read_perched(*tag, {half(0), half(2)}, {player.shoulders.size() + 1}, *pos,
                                 player.avatar->dimension, bundle, items);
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
        if (!tag) return false;
        if (!bird->animal_name().empty() || bird->animal_name_visible())
            if (!items.save_name || !items.save_name(*tag, *bird)) return false;
        locator::write(*tag, bird->locator.read());
        if (bird->gateway_wait) tag->set("PortalCooldown", equipped::Tag::int_(bird->gateway_wait));
        const auto again = read_perched(*tag, bird->uuid, bird->id, bird->position, player.avatar->dimension, bundle, items);
        if (!again || again->animal_name() != bird->animal_name() || again->animal_name_visible() != bird->animal_name_visible() ||
            again->locator.read() != bird->locator.read() || again->gateway_wait != bird->gateway_wait) return false;
        root.set(shoulder_names[side], std::move(*tag));
    }
    return true;
}

} // namespace circuit::server::anvil::players
