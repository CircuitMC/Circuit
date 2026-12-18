// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/contracts/version.hpp>
#include <expected>
#include <map>
#include <string>
#include <vector>

namespace circuit::server {

// Resolve the height-only subset of a data pack's final density. The result
// has one sample per block starting at shape.min_y. A spatial dependency
// anywhere in the graph, including an unused branch, is an error.
[[nodiscard]] std::expected<std::vector<double>, std::string> vertical_density(
    const auth::Json& expression, const std::map<std::string, std::string>& definitions,
    contracts::WorldShape shape, int cell_height);

} // namespace circuit::server
