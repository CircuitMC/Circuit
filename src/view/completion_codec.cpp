// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include <circuit/protocol/framing.hpp>
#include <stdexcept>

namespace circuit::server {

bool Wire::is_completion(std::int32_t id) const noexcept { return id == id_->sb_command_suggestion; }

protocol::Decoded<Wire::Completion> Wire::read_completion(protocol::Reader& fields) const {
    auto transaction = fields.varint();
    if (!transaction) return std::unexpected(transaction.error());
    auto text = fields.string();
    if (!text) return std::unexpected(text.error());
    if (fields.remaining()) return std::unexpected(protocol::CodecError::malformed);
    return Completion{*transaction, std::move(*text)};
}

Bytes Wire::suggestions(std::int32_t transaction, std::int32_t start, std::int32_t length,
                        std::span<const std::string_view> matches) const {
    constexpr auto units = static_cast<std::int32_t>(protocol::max_string_units);
    if (start < 0 || length < 0 || start > units || length > units - start)
        throw std::invalid_argument("invalid completion replacement range");

    // Even an empty match has a string length and a tooltip flag.
    const auto budget = protocol::FrameLimits{}.max_frame - protocol::varint_size(id_->command_suggestions);
    if (matches.size() > budget / 2) throw std::length_error("too many command suggestions");
    protocol::Writer fields;
    fields.varint(transaction).varint(start).varint(length).varint(static_cast<std::int32_t>(matches.size()));
    for (const auto match : matches) {
        fields.string(match).boolean(false);
        if (fields.size() > budget) throw std::length_error("command suggestions exceed the frame size");
    }
    return packet(id_->command_suggestions, fields);
}

} // namespace circuit::server
