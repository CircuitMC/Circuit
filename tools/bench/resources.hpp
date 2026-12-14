// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstddef>
#include <unordered_set>

namespace circuit::bench {

// Linked only into engine_resources. The scope covers a single call to advance.
// Rule requests and internal store visits have separate sets of keys.
struct Resources {
    std::size_t reads{}, writes{}, random_columns{}, allocations{}, allocated_bytes{};
    std::unordered_set<contracts::ChunkKey> columns, storage;

    void visit(contracts::ChunkKey key);

    void request(contracts::ChunkKey key, std::size_t& counter);
    static thread_local Resources* active;
};

class Collect {
public:
    explicit Collect(Resources& resources) { Resources::active = &resources; }
    ~Collect() { Resources::active = nullptr; }
    Collect(const Collect&) = delete;
    Collect& operator=(const Collect&) = delete;
};

std::size_t peak_rss_kib();

} // namespace circuit::bench
