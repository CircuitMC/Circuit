// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/anvil_projectiles.hpp"
#include "../server/entity_target.hpp"

namespace circuit::contracts { class CommandQueue; }
namespace circuit::server { struct CommandSource; }

namespace circuit::view {
// Storage writes in this queue cannot move a target or change its fields.
// A prefix or an unpublished world mutation still requires a new snapshot.
[[nodiscard]] bool entity_reads_ready(const server::CommandSource&, const contracts::CommandQueue&);
[[nodiscard]] std::expected<std::optional<gameplay::Entity>, server::EntityTargetError>
resolve_data_entity(std::string_view token, contracts::Vec3 origin, const server::CommandSource&,
                    const contracts::CommandQueue&, const protocol::ContentTables&);

[[nodiscard]] std::optional<protocol::nbt::Tag> entity_fields(const gameplay::Entity&, std::string_view key,
    const contracts::VersionBundle&, const server::anvil::projectiles::Projection&);
} // namespace circuit::view
