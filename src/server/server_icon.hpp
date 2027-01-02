// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace circuit::server {

// The picture of the server list, `server-icon.png`. It has 64 by 64 pixels.
// The answer is the picture for the clients, or why the file is no such picture.
// As on official servers, a file that is cut off behind its pixels or holds more
// than the picture passes, and clients receive a proper one (admin/icons).
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> read_icon(std::span<const std::byte> file);

// The form that the status takes.
[[nodiscard]] std::string icon_uri(std::span<const std::byte> png);

} // namespace circuit::server
