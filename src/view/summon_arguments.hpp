// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/rules.hpp>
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

// A summon needs its column, not a block at its height.
inline contracts::BlockPos column(const contracts::WorldShape& shape, contracts::Vec3 at) {
    auto cell = contracts::block_of(at);
    cell.y = shape.min_y;
    return cell;
}

// A bare summon uses the command source. Absolute integral X and Z
// refer to block centers, while tilde offsets always use the exact source.
inline std::optional<contracts::Vec3> position(std::span<const std::string_view> arguments,
                                               std::optional<contracts::Vec3> source) {
    if (arguments.empty()) return source;
    if (arguments.size() != 3) return {};
    auto point = source.value_or(contracts::Vec3{});
    const auto read = [&](std::string_view part, double& value, bool center) {
        if (!part.starts_with('~')) return coordinate(part, value, center);
        if (!source) return false;
        part.remove_prefix(1);
        double delta{};
        if (!part.empty() && !coordinate(part, delta, false)) return false;
        value += delta;
        return true;
    };
    if (!read(arguments[0], point.x, true) || !read(arguments[1], point.y, false) ||
        !read(arguments[2], point.z, true)) return {};
    return point;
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
                                  std::span<const std::string_view> arguments, contracts::DimensionId level,
                                  std::optional<contracts::Vec3> source = {}) {
    if (arguments.size() < 4 || !contracts::valid_dimension(static_cast<std::uint8_t>(level))) return {};
    Input result{};
    const auto pos = position(arguments.first(3), source);
    if (!pos || !contracts::within_border(*pos) || !gameplay::entity_level(bundle, bundle.shape(level), pos->y)) return {};
    result.position = *pos;
    result.data = arguments[3];
    for (auto part : arguments.subspan(4)) {
        result.data += ' ';
        result.data += part;
    }
    return result;
}

} // namespace circuit::view::summon_arguments
