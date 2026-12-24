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
[[nodiscard]] std::optional<std::string_view> saved_fault(const Entity&, const HostScope&, bool& needs_column);
// Why no engine can start with the entity.
[[nodiscard]] std::optional<std::string_view> opened_fault(const Entity&, const HostScope&);

[[nodiscard]] bool valid_portal_item(const Entity&, contracts::DimensionId);
[[nodiscard]] bool valid_gravity_item(const Entity&);
[[nodiscard]] bool valid_rocket_charge(const FireworkRocketPayload&);
[[nodiscard]] bool valid_arrow_data(const Entity&);
[[nodiscard]] bool valid_moving_record(const Entity&);
[[nodiscard]] bool canonical_name(const contracts::ComponentPatch&);
} // namespace circuit::gameplay
