// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <optional>
#include <span>

namespace circuit::view {
struct AttributeQuery {
    std::string_view target;
    contracts::AttributeKey attribute;
    bool base{};
    std::string modifier{};
    double scale{1}; // of the stored result
    // The amount that was asked for, if the modifier exists.
    [[nodiscard]] std::optional<double> read(const gameplay::AttributeReading&) const;
    [[nodiscard]] std::int32_t result(double value) const noexcept;
};

[[nodiscard]] std::expected<AttributeQuery, command_feedback::CommandError>
parse_attribute(std::string_view, std::span<const std::string_view>, std::int32_t protocol, bool creatures = false);
// Empty when players have no such attribute.
[[nodiscard]] std::optional<gameplay::AttributeReading>
player_reading(const AttributeQuery&, const gameplay::player::Attributes&);
// The answer, or the refusal without a reading.
[[nodiscard]] std::expected<protocol::nbt::Tag, command_feedback::CommandError>
attribute_reply(const AttributeQuery&, const protocol::nbt::Tag& name, const std::optional<gameplay::AttributeReading>&);
// The refusal for an entity that is not alive.
[[nodiscard]] command_feedback::CommandError attribute_body_error(const protocol::nbt::Tag& name);
} // namespace circuit::view
