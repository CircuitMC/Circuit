// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server::effect_data {

inline std::span<const std::string_view> sources(std::int32_t protocol) {
    static constexpr std::string_view all[]{"master", "music", "record", "weather", "block", "hostile",
                                           "neutral", "player", "ambient", "voice", "ui"};
    return std::span{all}.first(protocol == 772 ? 11 : 10);
}

inline bool delta_valid(contracts::Vec3 delta) {
    constexpr auto bound = std::numeric_limits<float>::max();
    return std::abs(delta.x) <= bound && std::abs(delta.y) <= bound && std::abs(delta.z) <= bound;
}

[[nodiscard]] std::optional<std::int32_t> particle(std::int32_t protocol, std::string_view name);

} // namespace circuit::server::effect_data

namespace circuit::view {
// Whether a particle exists, with or without options.
[[nodiscard]] bool known_particle(std::int32_t protocol, std::string_view name);
} // namespace circuit::view
