// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::hostile_living {
[[nodiscard]] constexpr bool resident(gameplay::EntityKind k) {
    return k == gameplay::EntityKind::witch || k == gameplay::EntityKind::cat;
}
[[nodiscard]] inline bool supported_kind(const gameplay::Entity& e) {
    return e.kind == gameplay::EntityKind::enderman || e.kind == gameplay::EntityKind::breeze ||
           e.fire_mob() || resident(e.kind);
}
[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view id) noexcept;
[[nodiscard]] std::optional<std::string_view> fault(
    const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);
[[nodiscard]] bool cold(const gameplay::Entity&);
void write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId, contracts::ChunkPos,
    const contracts::VersionBundle&, contracts::DimensionId, std::string_view& reason);
} // namespace circuit::server::anvil::hostile_living
