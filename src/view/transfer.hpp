// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include <cstdint>
#include <expected>
#include <string>

namespace circuit::view::transfer {
struct Destination {
    std::string host;
    std::uint16_t port{25565};
    std::string_view recipients;
};
[[nodiscard]] std::expected<Destination, command_feedback::CommandError> parse(std::string_view text, bool modern);
} // namespace circuit::view::transfer
