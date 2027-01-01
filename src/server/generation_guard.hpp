// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace circuit::server {

// Says that a part of the world was left out: the first time with its place
// and the reason, then whenever the number of its chunks has grown tenfold.
// The world continues without that part.
class SkipLog {
public:
    void operator()(std::string_view part, contracts::ChunkPos pos, std::string_view reason) const noexcept;

private:
    static constexpr std::size_t limit = 64;
    mutable std::mutex lock_;
    mutable std::vector<std::pair<std::string, std::uint64_t>> told_;
};

// The parts that every world of this process has left out so far. The official
// packs leave out none: a comparison or a test of them checks for zero.
[[nodiscard]] std::uint64_t parts_left_out() noexcept;

// Terrain::with_features for a pass whose work depends on data packs. Where
// the pass cannot finish a column, that column keeps the terrain below it.
// The passes read only the seed, the packs and the terrain, so the same
// columns are left out in every visiting order and after a restart.
[[nodiscard]] gameplay::Terrain::Handle guarded_features(
    const contracts::VersionBundle&, gameplay::Terrain::Handle ground, std::vector<gameplay::BlockState> palette,
    gameplay::Terrain::Sample, gameplay::Terrain::InitialFluids = {}, gameplay::Terrain::InitialBlocks = {},
    gameplay::Terrain::InitialEntities = {}, std::vector<std::string> loot_tables = {});

} // namespace circuit::server
