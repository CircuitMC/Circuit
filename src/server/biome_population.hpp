// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biome_population.hpp>

namespace circuit::server {

[[nodiscard]] gameplay::BiomePopulation read_population(const contracts::VersionBundle&, const auth::Json& biome);

} // namespace circuit::server
