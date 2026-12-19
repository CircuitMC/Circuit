// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::livestock {

[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view name) noexcept;

// The importer owns UUID uniqueness, loaded terrain and final ID order.
// A rejected record leaves no partial actor in its result.
[[nodiscard]] std::optional<gameplay::Entity>
read(const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId,
     contracts::ChunkPos slot, const contracts::VersionBundle&, contracts::DimensionId);

[[nodiscard]] bool supported(const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);

// Append only the species and living fields after the common entity header.
void write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&);

} // namespace circuit::server::anvil::livestock
