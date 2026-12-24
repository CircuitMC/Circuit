// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server::common {
inline constexpr std::size_t cookie_limit = 5 * 1024;
inline constexpr std::size_t serverbound_limit = 32767;
inline constexpr std::size_t clientbound_limit = 1024 * 1024;

// Byte spans borrow the enclosing packet. A missing entry differs from an
// entry stored with zero bytes. Neither implies a player identity.
struct Cookie {
    std::string key;
    std::optional<std::span<const std::byte>> value;
};
struct Payload {
    std::string channel;
    std::span<const std::byte> bytes;
};
struct Click {
    std::string action;
    std::optional<protocol::nbt::Tag> payload;
};

[[nodiscard]] protocol::Decoded<Cookie> cookie(protocol::Reader&);
[[nodiscard]] protocol::Decoded<Payload> payload(protocol::Reader&);
[[nodiscard]] protocol::Decoded<Click> click(protocol::Reader&);
} // namespace circuit::server::common
