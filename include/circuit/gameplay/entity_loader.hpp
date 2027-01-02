// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <vector>

namespace circuit::gameplay {
// Builds the bodies of a summon with data. The simulation keeps no saved form
// of an entity, so the host supplies the reader of its files, the same one to
// live execution and journal replay.
struct LoadedEntity {
    Entity body;          // without an id; a UUID only when the data gives one
    std::size_t vehicle{}; // the index of what it rides, its own for none
};
struct EntityOrigin {
    contracts::DimensionId level{};
    std::uint64_t now{};
    // Uniform in [0, bound), for fields that a new entity draws.
    std::function<std::int32_t(std::int32_t bound)> draw;
    // Whether the UUID of an owner is one of a player or of another entity.
    // Empty when the world knows neither.
    std::function<std::optional<bool>(entity::Uuid)> player;
    // Whether the level has a raid with this number.
    std::function<bool(std::int32_t)> raid;
};
struct EditedEntity {
    Entity body;
    bool dead{}; // the edit left it no health
};
struct EntityLoader {
    std::function<std::expected<std::vector<LoadedEntity>, OperationFault>(
        const contracts::VersionBundle&, const contracts::SummonData&, const EntityOrigin&)> summon{};
    // The entity as an edit of its saved form leaves it, with its identity, its seat and its passengers.
    std::function<std::expected<EditedEntity, OperationFault>(
        const contracts::VersionBundle&, const contracts::EditEntity&, const Entity&, const EntityOrigin&)> edit{};
    explicit operator bool() const noexcept { return bool(summon); }
};
} // namespace circuit::gameplay
