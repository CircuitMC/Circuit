// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "waypoint_edit.hpp"
#include "../server/command_target.hpp"
#include <circuit/runtime/engine.hpp>

namespace circuit::view::waypoint_edit {
[[nodiscard]] bool concealed(const gameplay::PlayerInventory&);

struct Subject {
    contracts::PlayerKey player{};
    contracts::EntityId actor{};
    contracts::DimensionId level{};
    contracts::Vec3 position{};
    contracts::LocatorSettings settings{};
    std::string holder;
    Tag name;
    bool concealed{};

    [[nodiscard]] double range(bool receive, bool base) const;
};
[[nodiscard]] std::expected<Subject, CommandError> resolve(
    const runtime::Engine&, std::string_view token, std::span<const server::CommandPlayer>,
    const server::CommandPlayer& sender, const gameplay::Scoreboard*, const contracts::CommandQueue&);
[[nodiscard]] Tag directory(const runtime::Engine&, contracts::DimensionId, std::span<const server::CommandPlayer>,
                            const gameplay::Scoreboard*, const contracts::CommandQueue&);
[[nodiscard]] contracts::LocatorIcon styled(const contracts::LocatorSettings&, std::string_view holder,
                                           const gameplay::Scoreboard*);
} // namespace circuit::view::waypoint_edit
