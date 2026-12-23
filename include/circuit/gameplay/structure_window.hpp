// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/structure_program.hpp>

namespace circuit::gameplay {

// A fill owns the window from admission to release. Check every missing
// column in visit order before publishing the first one. Cancelling the
// command discards both planned cells and newly discovered origins.
class StructureWindow {
public:
    using ChunkPos = contracts::ChunkPos;
    [[nodiscard]] bool prepare(const contracts::VersionBundle&, contracts::DimensionId,
        std::span<const ChunkPos> positions, const StructureProgram*, const PendingStructures&,
        std::size_t pending_bytes, const StructureProgram::Existing& complete);

    [[nodiscard]] StructureBirth* find(ChunkPos pos) {
        auto it = columns_.find(pos);
        return it == columns_.end() ? nullptr : &it->second;
    }

private:
    std::map<ChunkPos, StructureBirth> columns_;
};
} // namespace circuit::gameplay
