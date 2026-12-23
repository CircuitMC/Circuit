// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <bitset>
#include <string>
#include <vector>

namespace circuit::server {

// One list of named placed features per possible biome, for a single
// decoration step. A shared placement gets one index in every column.
using FeatureSchedule = std::vector<std::vector<std::string>>;
struct FeatureEntry {
    std::string id;
    std::bitset<256> biomes;
};

[[nodiscard]] std::vector<FeatureEntry> feature_order(const FeatureSchedule& schedule);

} // namespace circuit::server
