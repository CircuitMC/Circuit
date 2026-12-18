// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/flat.hpp>
#include <span>
#include <string_view>

namespace circuit::server {

// A dry, fixed-plains overworld with a height-only solid mask. Each
// condition sees the original run depths, never earlier replacements.
[[nodiscard]] std::expected<gameplay::FlatLayers, std::string> surface_column(
    const contracts::VersionBundle& bundle, const auth::Json& rule,
    std::string_view fill, std::span<const double> density);

} // namespace circuit::server
