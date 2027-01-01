// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

// The particles that need more than their name. The wanted bytes and errors
// are recorded in tests/fixtures/probes/seen/particles-*.
namespace circuit::server::particle_options {

// The type number of a particle with options; nothing for other names.
[[nodiscard]] std::optional<std::int32_t> type(std::int32_t protocol, std::string_view name);

// The options as they follow the type number in a packet, or the reason
// that the server gives for refusing them.
[[nodiscard]] std::expected<protocol::Bytes, std::string> encode(std::int32_t protocol, std::string_view name,
                                                                 const protocol::nbt::Tag& options,
                                                                 const protocol::ComponentContext& context = {});
} // namespace circuit::server::particle_options
