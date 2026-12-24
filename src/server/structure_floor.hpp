// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "aquifer.hpp"
#include "spatial_density.hpp"
#include "structure_program.hpp"

namespace circuit::server {
bool needs_structure_stages(const data::DataPacks&);
StructureFloor structure_floor(SpatialDensity, contracts::WorldShape, int sea, std::optional<Aquifer>);
} // namespace circuit::server
