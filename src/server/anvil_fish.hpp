// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::fish {

[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view) noexcept;
[[nodiscard]] std::optional<std::string_view> fault(
    const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId, contracts::ChunkPos,
    const contracts::VersionBundle&, contracts::DimensionId, std::string_view& reason);
// A selected scalar does not need a copy of a potentially large tag list.
void write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&, bool include_tags = true);

} // namespace circuit::server::anvil::fish
