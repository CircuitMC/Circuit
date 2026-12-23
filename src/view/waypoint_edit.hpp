// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include <circuit/contracts/waypoint.hpp>
#include <expected>
#include <span>

namespace circuit::view::waypoint_edit {
using contracts::WaypointChange;
using protocol::nbt::Tag;
using command_feedback::CommandError;

enum class Query { change, base, value };
struct Request {
    WaypointChange effect{};
    Query query{};
    std::string_view target;
    bool reset{}, hex{};
    [[nodiscard]] bool range() const noexcept {
        return effect.action == WaypointChange::Action::receive || effect.action == WaypointChange::Action::transmit;
    }
};
[[nodiscard]] bool range_id(std::string_view name);
[[nodiscard]] std::expected<Request, CommandError> parse(std::string_view text, std::span<const std::string_view> args);
[[nodiscard]] std::optional<std::int32_t> team_color(unsigned index);
[[nodiscard]] Tag feedback(const Request&, Tag name, double range);
[[nodiscard]] Tag missing_attribute(const Request&, Tag name);
} // namespace circuit::view::waypoint_edit
