// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::hostile_living {
[[nodiscard]] constexpr bool resident(gameplay::EntityKind k) {
    return k == gameplay::EntityKind::witch || k == gameplay::EntityKind::cat;
}
inline constexpr std::array ground_kinds{
    gameplay::EntityKind::creeper, gameplay::EntityKind::spider, gameplay::EntityKind::cave_spider,
    gameplay::EntityKind::silverfish, gameplay::EntityKind::iron_golem, gameplay::EntityKind::warden,
    gameplay::EntityKind::slime, gameplay::EntityKind::magma_cube
};
[[nodiscard]] inline bool ground(gameplay::EntityKind kind) {
    return std::ranges::contains(ground_kinds, kind);
}
[[nodiscard]] inline bool supported_kind(const gameplay::Entity& e) {
    return e.kind == gameplay::EntityKind::enderman || e.kind == gameplay::EntityKind::breeze ||
           e.fire_mob() || resident(e.kind) || ground(e.kind);
}
[[nodiscard]] std::optional<gameplay::EntityKind> kind(std::string_view id) noexcept;
// The attributes that a creature with the size of this record always saves.
[[nodiscard]] protocol::nbt::Tag natural_attributes(const protocol::nbt::Tag& record, gameplay::Entity body, int protocol);
[[nodiscard]] std::optional<std::string_view> fault(
    const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);
[[nodiscard]] bool cold(const gameplay::Entity&);
void write(protocol::nbt::Tag&, const gameplay::Entity&, const contracts::VersionBundle&);
[[nodiscard]] std::optional<gameplay::Entity> read(
    const protocol::nbt::Tag&, gameplay::EntityKind, entity::Uuid, contracts::EntityId, contracts::ChunkPos,
    const contracts::VersionBundle&, contracts::DimensionId, std::string_view& reason);
} // namespace circuit::server::anvil::hostile_living
