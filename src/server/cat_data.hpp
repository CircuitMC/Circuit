// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/cat.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <string_view>
#include <utility>

namespace circuit::server::cat_data {

// Explicit spawns and cold records both carry UUIDs as four signed
// integers. Preserve all bits, including an explicitly supplied zero.
[[nodiscard]] inline bool field(contracts::CatProfile& p, std::string_view name,
                                const protocol::nbt::Tag& value) {
    using protocol::nbt::TagType;
    if (name == "variant") {
        if (value.type() != TagType::string) return false;
        auto key = std::string_view(value.text());
        if (key.starts_with("minecraft:")) key.remove_prefix(10);
        const auto& names = contracts::cat_variants;
        const auto at = std::ranges::find_if(names, [key](auto id) { return id.substr(10) == key; });
        if (at == names.end()) return false;
        p.variant = static_cast<contracts::CatVariant>(at - names.begin());
        return true;
    }
    if (name == "Owner" || name == "LoveCause") {
        if (value.type() != TagType::int_array || value.array().size() != 4) return false;
        const auto pair = [&](unsigned i) {
            return (std::uint64_t{static_cast<std::uint32_t>(value.array()[i])} << 32) |
                   static_cast<std::uint32_t>(value.array()[i + 1]);
        };
        (name == "Owner" ? p.owner : p.love_cause) = contracts::PlayerKey{pair(0), pair(2)};
        return true;
    }
    if (value.type() < TagType::byte_ || value.type() > TagType::long_) return false;
    const auto n = value.integer();
    if (name == "Age" && std::in_range<std::int32_t>(n)) p.age = static_cast<std::int32_t>(n);
    else if (name == "ForcedAge" && n >= 0 && std::in_range<std::int32_t>(n))
        p.forced_age = static_cast<std::int32_t>(n);
    else if (name == "InLove" && n >= 0 && n <= 600) p.in_love = static_cast<std::uint16_t>(n);
    else if (name == "Sitting" && value.type() == TagType::byte_ && (n == 0 || n == 1)) p.sitting = n != 0;
    else if (name == "CollarColor" && n >= 0 && n < 16) p.collar = static_cast<std::uint8_t>(n);
    else return false;
    return true;
}

} // namespace circuit::server::cat_data
