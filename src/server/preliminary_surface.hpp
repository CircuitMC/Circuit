// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <optional>

namespace circuit::server {

// Northwest, northeast, southwest, southeast. A scan may reach the
// bottom without finding a crossing, even at the lowest sample.
using PreliminarySurface = std::array<std::optional<int>, 4>;

} // namespace circuit::server
