// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace circuit::contracts {

// Stable local order. The data pack registry in 772 has a different
// order from the protocol 769 built-ins.
enum class CatVariant : std::uint8_t {
    tabby, black, red, siamese, british_shorthair, calico, persian, ragdoll, white, jellie, all_black
};
inline constexpr std::array<std::string_view, 11> cat_variants{
    "minecraft:tabby", "minecraft:black", "minecraft:red", "minecraft:siamese", "minecraft:british_shorthair",
    "minecraft:calico", "minecraft:persian", "minecraft:ragdoll", "minecraft:white", "minecraft:jellie",
    "minecraft:all_black"
};

struct CatProfile {
    std::optional<PlayerKey> owner{}, love_cause{};
    std::int32_t age{}, forced_age{};
    std::uint16_t in_love{};
    CatVariant variant{CatVariant::black};
    std::uint8_t collar{14};
    // The order survives unloading. A sitting pose is chosen on an AI turn.
    bool sitting{};
    [[nodiscard]] bool valid() const noexcept {
        return variant <= CatVariant::all_black && collar < 16 && in_love <= 600 && forced_age >= 0;
    }
    bool operator==(const CatProfile&) const = default;
};

} // namespace circuit::contracts
