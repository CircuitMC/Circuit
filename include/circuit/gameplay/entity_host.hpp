// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <optional>
#include <string_view>

// What a saved world accepts of a single entity. A checkpoint, a restored
// engine and the commands that create or move entities ask the same questions.
namespace circuit::gameplay {

struct HostScope {
    const contracts::VersionBundle& bundle;
    contracts::DimensionId level{};
    contracts::Tick now{};
    std::uint64_t next_id{};
};

// Why no checkpoint can hold the entity, and whether its column must exist.
// What no engine can start with is no checkpoint either.
// The components that it carries are checked by storage/entity_components.hpp.
[[nodiscard]] std::optional<std::string_view> saved_fault(const Entity&, const HostScope&, bool& needs_column);
// Why no engine can start with the entity.
[[nodiscard]] std::optional<std::string_view> opened_fault(const Entity&, const HostScope&);

// Why neither a checkpoint nor an engine takes the record of a player. What
// one record cannot show, such as a second customer, is not in here.
[[nodiscard]] std::optional<std::string_view> restored_player_fault(const PlayerInventory&, const contracts::VersionBundle&); // an engine
[[nodiscard]] std::optional<std::string_view> player_fault(const PlayerInventory&, const contracts::VersionBundle&);

[[nodiscard]] bool valid_portal_item(const Entity&, contracts::DimensionId);
[[nodiscard]] bool valid_gravity_item(const Entity&);
[[nodiscard]] bool moving_record(const Entity&);
} // namespace circuit::gameplay
