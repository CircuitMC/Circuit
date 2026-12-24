// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"

namespace circuit::server::anvil::equipped {
using Stacks = projectiles::Stacks;
using ItemWriter = decltype(projectiles::Projection::item);
using Tag = protocol::nbt::Tag;

[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view);
[[nodiscard]] bool cold(const gameplay::Entity&);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId, contracts::ChunkPos,
    const contracts::VersionBundle&, contracts::DimensionId, const Stacks&, std::string_view& reason);
[[nodiscard]] bool write(Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                         contracts::DimensionId, const Stacks&);
[[nodiscard]] bool project(Tag&, const gameplay::Entity&, const contracts::VersionBundle&, const ItemWriter&);
[[nodiscard]] std::optional<Tag> shoulder(const gameplay::Entity&, const contracts::VersionBundle&, const ItemWriter&);

// A template or a summon can omit fields. Region input additionally
// requires that the complete record can be projected without loss.
[[nodiscard]] bool load_profile(const Tag&, gameplay::Entity&, int protocol, const Stacks&);
[[nodiscard]] bool save_profile(Tag&, const gameplay::Entity&, int protocol, const ItemWriter&);
[[nodiscard]] bool load_gear(const Tag&, gameplay::Entity&, int protocol, const Stacks&);
[[nodiscard]] bool save_gear(Tag&, const gameplay::Entity&, int protocol, const ItemWriter&);

} // namespace circuit::server::anvil::equipped
