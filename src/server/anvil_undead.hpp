// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"

namespace circuit::server::anvil::undead {
using Stacks = projectiles::Stacks;
using ItemWriter = decltype(projectiles::Projection::item);
[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view);
// A candidate for the ordinary reader, only under explicit substitution.
[[nodiscard]] std::optional<protocol::nbt::Tag> repair_zombie(
    const protocol::nbt::Tag&, int protocol, std::vector<std::string>& losses);
// The attributes that the kind saves by itself with these effects.
[[nodiscard]] protocol::nbt::Tag natural_attributes(const gameplay::Entity&, int protocol);
[[nodiscard]] bool cold(const gameplay::Entity&);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId,
    contracts::ChunkPos, const contracts::VersionBundle&, contracts::DimensionId,
    const Stacks&, std::string_view& reason);
[[nodiscard]] bool write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                         contracts::DimensionId, const Stacks&);
[[nodiscard]] bool project(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                           const ItemWriter&, bool region = false);
} // namespace circuit::server::anvil::undead
