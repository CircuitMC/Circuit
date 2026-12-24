// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::livestock {

[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view name) noexcept;

// The importer owns UUID uniqueness, loaded terrain and final ID order.
// A rejected record leaves no partial actor in its result.
[[nodiscard]] std::optional<gameplay::Entity>
read(const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId,
     contracts::ChunkPos slot, const contracts::VersionBundle&, contracts::DimensionId,
     const projectiles::Stacks& = {});

[[nodiscard]] bool supported(const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);

// Shared by livestock, endermites and fish. The legacy save keeps only
// HurtByTimestamp. Newer saves may name both sources and their clocks.
[[nodiscard]] protocol::nbt::Tag cause(contracts::PlayerKey);
[[nodiscard]] std::optional<contracts::PlayerKey> read_cause(const protocol::nbt::Tag&);
void write_attacker(protocol::nbt::Tag&, const gameplay::Entity&);
[[nodiscard]] bool read_attacker(const protocol::nbt::Tag&, gameplay::Entity&, const contracts::VersionBundle&);

// Encode one status effect, including its hidden levels, for living data.
[[nodiscard]] std::optional<protocol::nbt::Tag> effect_record(const gameplay::effects::Effect&);

// Append only the species and living fields after the common entity header.
[[nodiscard]] bool write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&,
                         const projectiles::Stacks& = {});

} // namespace circuit::server::anvil::livestock
