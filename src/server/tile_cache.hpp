// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <mutex>
#include <optional>
#include <vector>

namespace circuit::server {

// Remembers values of a pure function of a horizontal position, shared by
// every request to one immutable generator. A slot holds the last position
// that mapped to it. Eviction costs time and never changes a result.
template<class Value, int side>
class TileCache {
    static_assert((side & (side - 1)) == 0);
    struct Slot {
        contracts::ChunkPos key{};
        std::optional<Value> value;
    };
    mutable std::mutex mutex_;
    mutable std::vector<Slot> slots_;
    static std::size_t index(contracts::ChunkPos p) noexcept {
        return static_cast<std::size_t>((p.z & (side - 1)) * side + (p.x & (side - 1)));
    }
public:
    template<class Make>
    [[nodiscard]] Value get(contracts::ChunkPos key, Make&& make) const {
        {
            const std::lock_guard lock(mutex_);
            if (slots_.empty()) slots_.resize(side * side);
            const auto& slot = slots_[index(key)];
            if (slot.value && slot.key == key) return *slot.value;
        }
        auto value = make();
        const std::lock_guard lock(mutex_);
        slots_[index(key)] = {key, value};
        return value;
    }
};

} // namespace circuit::server
