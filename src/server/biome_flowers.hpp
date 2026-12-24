// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/growth.hpp>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace circuit::server {

using BiomeFlowers = std::map<std::string, std::vector<std::shared_ptr<const gameplay::Growth>>, std::less<>>;
// One plant of each feature of the type `flower` that a biome's list holds, by
// the biome's id and in the order of its features. A biome without any is not
// here; a feature that Circuit cannot place is left out.
[[nodiscard]] BiomeFlowers biome_flowers(const contracts::VersionBundle&, const data::DataPacks&);

} // namespace circuit::server
