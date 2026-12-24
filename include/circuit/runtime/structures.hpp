// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <optional>
#include <string>
#include <vector>

namespace circuit::runtime {

class Engine;
struct StructureLocation {
    std::vector<std::string> present;
    std::vector<std::string> unresolved;
};

// Return no value when the column containing the point is unknown.
// A reference without an origin leaves only its own type unresolved.
[[nodiscard]] std::optional<StructureLocation> structures_at(
    const Engine&, contracts::DimensionId, contracts::BlockPos);

} // namespace circuit::runtime
