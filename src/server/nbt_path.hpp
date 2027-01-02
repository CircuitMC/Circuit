// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server::nbt_path {
using protocol::nbt::Tag;

// Compiled functions can outlive the original command text. Each step owns
// its key and records the byte offset for a missing-path diagnostic.
struct Step {
    enum Kind { field, index, all, filter, test } kind; // test: the value itself must match
    std::size_t prefix;
    std::string key{};
    int position{};
    Tag pattern{};
};
using Path = std::vector<Step>;
using Values = std::vector<Tag>;

// Parse one path up to the first space outside a quoted key or filter.
// On success the last step gives the number of bytes consumed.
[[nodiscard]] std::optional<Path> parse(std::string_view text, bool tests = false); // tests: with {...} at the root and behind a key
// Whether a value has everything the pattern names. The items of a list are
// found in any order, and only an empty list has nothing.
[[nodiscard]] bool matches(const Tag& value, const Tag& pattern);
[[nodiscard]] bool array(const Tag& value);
[[nodiscard]] bool selected(const Step&, const Tag&, std::size_t index, std::size_t length);

// A positive error offset identifies the first empty result. Zero denotes
// a resource limit, which cannot satisfy a negative condition.
[[nodiscard]] std::expected<Values, std::size_t> select(Tag root, std::span<const Step> path);
} // namespace circuit::server::nbt_path
