// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <array>
#include <optional>
#include <set>

namespace circuit::gameplay {

// One level, between consecutive chunk stages. Replay the last completed
// entity steps in id order, then this batch's block writes in command order.
// The two official servers agree on a four-column window: hitting a recent
// column does not renew its place. On a miss, falling blocks and primed TNT
// visit the column without keeping it. The other six kinds and writes keep
// it accessible, at border level, through the next chunk stage. A hopper
// that looked for items in its last turn does so after the entities.
class ColumnAccess {
public:
    void entity(const EntityHeader& e, Tick completed) {
        if (!completed || e.last_tick != completed || e.returns) return;
        entity(contracts::chunk_of(contracts::block_of(e.position)), e.kind);
    }

    void entity(ChunkPos pos, EntityKind kind) {
        visit(pos, kind != EntityKind::falling_block && kind != EntityKind::primed_tnt);
    }

    static bool ticked_hopper(const BlockEntity& e, Tick completed) {
        return completed && e.kind == BlockType::hopper && e.ticked == completed;
    }

    void hopper(BlockPos pos) { visit(contracts::chunk_of(pos), true); }
    void hopper(BlockPos pos, const BlockEntity& e, Tick completed) {
        if (ticked_hopper(e, completed)) hopper(pos);
    }
    void write(ChunkPos pos) { visit(pos, true); }
    [[nodiscard]] bool holds(ChunkPos pos) const { return held_.contains(pos); }

private:
    void visit(ChunkPos pos, bool keep) {
        if (std::ranges::find(recent_, std::optional{pos}) != recent_.end()) return;
        recent_[next_] = pos;
        next_ = (next_ + 1) % recent_.size();
        if (keep) held_.insert(pos);
    }

    std::array<std::optional<ChunkPos>, 4> recent_{};
    std::size_t next_{};
    std::set<ChunkPos> held_;
};

} // namespace circuit::gameplay
