// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <map>

namespace circuit::runtime {
// Query order is the signed packed column key, with Z in the high half.
struct ForcedOrder {
    bool operator()(contracts::ChunkPos a, contracts::ChunkPos b) const {
        if (a.z != b.z) return a.z < b.z;
        return static_cast<std::uint32_t>(a.x) < static_cast<std::uint32_t>(b.x);
    }
};
using ForcedColumns = std::map<contracts::ChunkPos, std::vector<std::uint32_t>, ForcedOrder>;

// A program can query marks changed earlier in the call. Save decisions
// for untouched dimensions belong to the session that owns the save.
struct ForcedChunks {
    std::array<ForcedColumns, contracts::dimension_count> columns;
    std::uint64_t next{2};
    std::array<std::optional<bool>, contracts::dimension_count> save{};
    bool operator==(const ForcedChunks&) const = default;
};
} // namespace circuit::runtime
