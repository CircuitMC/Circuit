// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include <circuit/gameplay/attributes.hpp>
#include <expected>
#include <span>

namespace circuit::view {
struct AttributeQuery {
    std::string_view target;
    gameplay::attributes::Attribute attribute;
    bool base{};
    std::string modifier{};
    double scale{1}; // of the stored result alone
};

[[nodiscard]] std::expected<AttributeQuery, command_feedback::CommandError>
parse_attribute(std::string_view, std::span<const std::string_view>);
[[nodiscard]] std::expected<protocol::nbt::Tag, command_feedback::CommandError>
attribute_reply(const AttributeQuery&, std::string_view name, const gameplay::attributes::Instance&);
// What `execute store` sees of a query that succeeds.
[[nodiscard]] std::int32_t attribute_result(const AttributeQuery&, const gameplay::attributes::Instance&);
} // namespace circuit::view
