// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"

namespace circuit::server::anvil::village {
using Stacks = projectiles::Stacks;
[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view);
// The attributes that the kind saves by itself with these effects.
[[nodiscard]] protocol::nbt::Tag natural_attributes(const gameplay::Entity&, int protocol);
[[nodiscard]] bool cold(const gameplay::Entity&);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId,
    contracts::ChunkPos, const contracts::VersionBundle&, contracts::DimensionId,
    const Stacks&, std::string_view& reason);
[[nodiscard]] bool write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                         contracts::DimensionId, const Stacks&);
using ItemWriter = decltype(projectiles::Projection::item);
[[nodiscard]] bool write_profile(protocol::nbt::Tag&, const gameplay::Entity&, const ItemWriter&);
// A view of a live actor may contain ongoing motion, damage and contacts.
// Saving to a region additionally requires a reversible item encoding.
[[nodiscard]] bool project(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                           const ItemWriter&, bool region = false);
[[nodiscard]] bool read_profile(const protocol::nbt::Tag&, gameplay::Entity&, const Stacks&);
} // namespace circuit::server::anvil::village
