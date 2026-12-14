// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/net/link.hpp>
#include <optional>
#include <vector>

namespace circuit::net {

// A listener owns its reactor number until it has drained and is destroyed.
// Only that reactor allocates or recycles slots.
class ConnectionIds {
public:
    explicit ConnectionIds(std::optional<std::uint16_t> requested);
    ~ConnectionIds();
    ConnectionIds(const ConnectionIds&) = delete;
    ConnectionIds& operator=(const ConnectionIds&) = delete;

    [[nodiscard]] std::uint16_t reactor() const { return reactor_; }
    [[nodiscard]] std::optional<ConnId> acquire();
    void unpublished(ConnId id) { free_.push_back(id); }
    void release(ConnId id);

private:
    std::uint16_t reactor_;
    std::uint32_t first_generation_, highest_generation_, next_slot_{1};
    std::vector<ConnId> free_;
};

} // namespace circuit::net
