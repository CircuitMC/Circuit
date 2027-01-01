// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <cstdint>
#include <string>
#include <string_view>

// What the official servers tell a client whose packet they cannot take. The
// text names the packet, so a player can report it. Recorded with join/inputs
// and join/early.
namespace circuit::server::refusal {
// The detail of a packet whose fields cannot be read.
[[nodiscard]] std::string undecodable(std::string_view packet);
// The detail of a packet with bytes behind its last field. The official text
// also has an internal class name, which differs between builds.
[[nodiscard]] std::string oversized(std::string_view state, std::string_view packet, std::size_t extra);
[[nodiscard]] std::string unknown(std::int32_t id);

// A reason for Outbox::kick that carries one argument of the generic text.
[[nodiscard]] std::string generic(std::string_view detail);
// The component of a kick reason: a key with its argument, or plain words.
[[nodiscard]] protocol::nbt::Tag component(std::string_view reason);
// The same as JSON, which the login state uses.
[[nodiscard]] std::string json(std::string_view reason);
} // namespace circuit::server::refusal
