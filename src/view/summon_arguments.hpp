// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <charconv>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace circuit::view::summon_arguments {

inline bool coordinate(std::string_view token, double& v, bool center) {
    if (token.empty() || token.find_first_not_of("-.0123456789") != std::string_view::npos) return false;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), v, std::chars_format::fixed);
    if (error != std::errc{} || end != token.data() + token.size() || !std::isfinite(v)) return false;
    if (center && !token.contains('.')) v += 0.5;
    return true;
}

inline bool timer(std::string_view token, std::int32_t& v) {
    if (token.empty()) return false;
    const auto digits = token.substr(token.starts_with('-') ? 1 : 0);
    if (digits.size() > 1 && digits.starts_with('0')) return false;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), v);
    return error == std::errc{} && end == token.data() + token.size();
}

struct Input {
    contracts::Vec3 position;
    std::string data;
};

inline std::optional<Input> parse(const contracts::VersionBundle& bundle,
                                  std::span<const std::string_view> arguments, contracts::DimensionId level) {
    if (arguments.size() < 4 || !contracts::valid_dimension(static_cast<std::uint8_t>(level))) return {};
    Input result{};
    auto& pos = result.position;
    if (!coordinate(arguments[0], pos.x, true) || !coordinate(arguments[1], pos.y, false) ||
        !coordinate(arguments[2], pos.z, true) || !contracts::within_border(pos) ||
        !bundle.shape(level).contains_position_y(pos.y)) return {};
    result.data = arguments[3];
    for (auto part : arguments.subspan(4)) {
        result.data += ' ';
        result.data += part;
    }
    return result;
}

} // namespace circuit::view::summon_arguments
