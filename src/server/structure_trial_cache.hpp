// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include <mutex>
#include <stdexcept>

namespace circuit::server::jigsaw {

// All owners of this cache share the same immutable seed, shape and
// pool resources. Pieces refer to entries owned by those shared pools.
template<class Key>
class AssemblyCache {
    struct Row {
        Key script{};
        contracts::ChunkPos column{};
        std::size_t cost{};
        std::optional<Assembly> value;
    };
    mutable std::mutex lock_;
    mutable std::array<Row, 32> cache_{};
public:
    template<class Assemble>
    std::optional<Assembly> select(const Key& script, contracts::ChunkPos column,
                                   std::size_t& remaining, Assemble assemble) const {
        const auto slot = (static_cast<unsigned>(column.x) +
                           static_cast<unsigned>(column.z) * 73u) & 31u;
        {
            const std::lock_guard guard(lock_);
            const auto& row = cache_[slot];
            if (script == row.script && column == row.column) {
                // A cached start must never make an over-budget request
                // admissible when a cold start would fail.
                if (row.cost > remaining) throw std::invalid_argument("excessive jigsaw assembly work");
                remaining -= row.cost;
                return row.value;
            }
        }
        const auto initial = remaining;
        auto result = assemble();
        if (!result || result->pieces.size() <= 768) {
            const std::lock_guard guard(lock_);
            cache_[slot] = {script, column, initial - remaining, result};
        }
        return result;
    }
};
using TrialCache = AssemblyCache<const TrialSettings*>;
using SettlementCache = AssemblyCache<std::string>;
} // namespace circuit::server::jigsaw
