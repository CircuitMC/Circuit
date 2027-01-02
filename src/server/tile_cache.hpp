// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <array>
#include <atomic>
#include <cstddef>
#include <deque>
#include <memory>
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
    [[nodiscard]] std::optional<Value> find(contracts::ChunkPos key) const {
        const std::lock_guard lock(mutex_);
        if (slots_.empty()) return std::nullopt;
        const auto& slot = slots_[index(key)];
        return slot.key == key ? slot.value : std::nullopt;
    }
    void keep(contracts::ChunkPos key, Value value) const {
        const std::lock_guard lock(mutex_);
        if (slots_.empty()) slots_.resize(side * side);
        slots_[index(key)] = {key, std::move(value)};
    }
    template<class Make>
    [[nodiscard]] Value get(contracts::ChunkPos key, Make&& make) const {
        if (auto known = find(key)) return *std::move(known);
        auto value = make();
        keep(key, value);
        return value;
    }
};

// The bytes that several caches keep between them.
struct CachePool {
    std::size_t limit;
    std::atomic<std::size_t> used{};
};

// One immutable value per tile. Each cache may keep `share` bytes of its own
// and more while the pool has room; then its value that came first gives way.
// The last value always stays, so that its next reader finds it.
template<class Value, int side>
class WeighedCache {
    static_assert((side & (side - 1)) == 0);
    struct Slot {
        contracts::ChunkPos key{};
        std::shared_ptr<Value> value;
        std::size_t bytes{};
    };
    CachePool& pool_;
    std::size_t share_;
    mutable std::mutex mutex_;
    mutable std::array<Slot, side * side> slots_{};
    mutable std::deque<std::size_t> order_;
    mutable std::size_t bytes_{};
    static std::size_t index(contracts::ChunkPos p) noexcept {
        return static_cast<std::size_t>((p.z & (side - 1)) * side + (p.x & (side - 1)));
    }
    void drop(std::size_t at) const {
        bytes_ -= slots_[at].bytes;
        pool_.used -= slots_[at].bytes;
        slots_[at] = {};
        std::erase(order_, at);
    }
public:
    WeighedCache(CachePool& pool, std::size_t share) : pool_(pool), share_(share) {}
    ~WeighedCache() { pool_.used -= bytes_; }
    WeighedCache(const WeighedCache&) = delete;
    WeighedCache& operator=(const WeighedCache&) = delete;
    [[nodiscard]] std::shared_ptr<Value> find(contracts::ChunkPos key) const {
        const std::lock_guard lock(mutex_);
        const auto& slot = slots_[index(key)];
        return slot.value && slot.key == key ? slot.value : nullptr;
    }
    void keep(contracts::ChunkPos key, std::shared_ptr<Value> value, std::size_t bytes) const {
        const auto at = index(key);
        const std::lock_guard lock(mutex_);
        if (slots_[at].value) drop(at);
        while (!order_.empty() && bytes_ + bytes > share_ && pool_.used + bytes > pool_.limit) drop(order_.front());
        slots_[at] = {key, std::move(value), bytes};
        bytes_ += bytes;
        pool_.used += bytes;
        order_.push_back(at);
    }
    [[nodiscard]] std::size_t bytes() const {
        const std::lock_guard lock(mutex_);
        return bytes_;
    }
};

} // namespace circuit::server
