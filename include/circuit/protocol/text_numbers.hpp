// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Numbers among the arguments of a translation, as the JSON of 1.21.4 gives
// them (tests/fixtures/commands/talk_arguments-1.21.4.txt).
namespace circuit::protocol::text_numbers {
// The smallest type that holds a number.
[[nodiscard]] inline nbt::Tag smallest(double n) {
    if (n != std::trunc(n) || std::abs(n) > 9e15) {
        if (static_cast<double>(static_cast<float>(n)) == n) return nbt::Tag::float_(static_cast<float>(n));
        return nbt::Tag::double_(n);
    }
    const auto whole = static_cast<std::int64_t>(n);
    if (whole == static_cast<std::int8_t>(whole)) return nbt::Tag::byte(static_cast<std::int8_t>(whole));
    if (whole == static_cast<std::int16_t>(whole)) return nbt::Tag::short_(static_cast<std::int16_t>(whole));
    if (whole == static_cast<std::int32_t>(whole)) return nbt::Tag::int_(static_cast<std::int32_t>(whole));
    return nbt::Tag::long_(whole);
}

[[nodiscard]] inline bool number(const nbt::Tag& tag) {
    return tag.type() >= nbt::TagType::byte_ && tag.type() <= nbt::TagType::double_;
}
[[nodiscard]] inline bool array(const nbt::Tag& tag) {
    return tag.type() == nbt::TagType::byte_array || tag.type() == nbt::TagType::int_array || tag.type() == nbt::TagType::long_array;
}

// A list of whole numbers of one type is an array.
[[nodiscard]] inline nbt::Tag arguments(std::vector<nbt::Tag> parts) {
    const auto all = [&](nbt::TagType type) { return std::ranges::all_of(parts, [&](const nbt::Tag& part) { return part.type() == type; }); };
    const auto numbers = [&]<class T>(T) {
        std::vector<T> out;
        for (const auto& part : parts) out.push_back(static_cast<T>(part.integer()));
        return out;
    };
    if (!parts.empty()) {
        if (all(nbt::TagType::byte_)) return nbt::Tag::byte_array(numbers(std::int8_t{}));
        if (all(nbt::TagType::int_)) return nbt::Tag::int_array(numbers(std::int32_t{}));
        if (all(nbt::TagType::long_)) return nbt::Tag::long_array(numbers(std::int64_t{}));
    }
    return nbt::list_elements(std::move(parts));
}
} // namespace circuit::protocol::text_numbers
