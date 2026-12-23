// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "registries.hpp"
#include <expected>
#include <variant>
#include <span>

namespace circuit::server::dialog {
using protocol::nbt::Tag;
struct Registry {
    const std::vector<RegistryEntries>& entries;
    std::span<const NumberedTags> tags{};
};
// The variant holds a zero-based registry index or a validated inline
// definition. The extra discriminant belongs only to the network encoder.
using Display = std::variant<std::int32_t, Tag>;
struct Failure {
    std::string reason;
    std::string missing{};
};
[[nodiscard]] std::expected<Display, Failure> parse(const Registry&, std::string_view);
[[nodiscard]] std::expected<Tag, Failure> definition(const Registry&, const Tag&);
} // namespace circuit::server::dialog
