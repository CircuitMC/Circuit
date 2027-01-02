// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>

namespace circuit::server::anvil::projectiles {

// Keep the level's registry and nested item codecs at the call site.
struct Stacks {
    std::function<std::optional<contracts::ItemStack>(const protocol::nbt::Tag&)> load;
    std::function<std::optional<protocol::nbt::Tag>(const contracts::ItemStack&)> save;
    std::function<std::optional<gameplay::BlockState>(const protocol::nbt::Tag&)> block;
    std::function<protocol::nbt::Tag(gameplay::BlockState)> state;
    // The paintings of the world's packs, as in protocol::ComponentContext.
    std::function<contracts::Hung(std::string_view)> painting{};
    std::function<std::optional<std::string>(contracts::Hung)> painting_name{};
};

// Project an active actor for read-only commands. A live stack can be
// inspected without claiming it can be exported to, and restored from,
// another server. The writer below always checks the reverse mapping.
struct Projection {
    std::function<std::optional<protocol::nbt::Tag>(const contracts::ItemStack&)> item;
    std::function<std::optional<protocol::nbt::Tag>(gameplay::BlockState)> block;
    std::function<std::optional<std::string>(contracts::Hung)> painting_name{};
};
struct Record {
    protocol::nbt::Tag fields;
    // Older player throws have no independent launch or fire flags.
    bool missing_launch{};
};
[[nodiscard]] std::optional<Record>
inspect(const gameplay::Entity&, const contracts::VersionBundle&, const Projection&);

// Legacy snowballs without a launch record keep the older importer.
[[nodiscard]] bool extended_throw(const protocol::nbt::Tag&);
[[nodiscard]] bool extended_throw(const gameplay::Entity&);
[[nodiscard]] bool supported(const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId);
[[nodiscard]] std::optional<gameplay::Entity>
read(const protocol::nbt::Tag&, entity::Uuid, std::optional<entity::Uuid> owner, contracts::EntityId,
     contracts::ChunkPos, const contracts::VersionBundle&, contracts::DimensionId, const Stacks&,
     bool defer_caster = false, const std::function<std::optional<bool>(entity::Uuid)>& known_player = {});
[[nodiscard]] std::optional<protocol::nbt::Tag>
write(const gameplay::Entity&, const contracts::VersionBundle&, contracts::DimensionId, const Stacks&);

} // namespace circuit::server::anvil::projectiles
