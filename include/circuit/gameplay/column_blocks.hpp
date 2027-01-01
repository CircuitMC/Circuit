// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <utility>
#include <vector>

namespace circuit::gameplay {

// The blocks of a level at one tick, kept packed and unpacked column by column.
class ColumnBlocks {
public:
    virtual ~ColumnBlocks() = default;
    // Appends the blocks of a column other than air, in ascending position.
    virtual void append(contracts::ChunkPos, std::vector<std::pair<contracts::BlockPos, std::uint32_t>>&) const = 0;
};

} // namespace circuit::gameplay
