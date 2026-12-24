// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/net/link.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace circuit::net {

struct QueryInfo {
    std::string motd, version, map, address;
    std::uint16_t port{};
    std::uint32_t maximum{};
};

// One instance per bound UDP socket. Only immutable public information
// crosses from the simulation into this reactor.
class QueryResponder {
public:
    using Endpoint = std::pair<std::string, std::uint16_t>;
    using Time = std::chrono::steady_clock::time_point;
    explicit QueryResponder(QueryInfo info) : info_(std::move(info)) {}
    std::vector<std::byte> reply(Time now, const Endpoint& source, std::span<const std::byte> request,
                                 const PlayerListing& listing);

private:
    struct Challenge {
        Time until;
        std::uint32_t value;
        std::array<std::byte, 4> id;
    };
    QueryInfo info_;
    std::map<Endpoint, Challenge> challenges_;
    std::deque<std::pair<Time, Endpoint>> deadlines_;
    Time reset_{};
    unsigned issued_{}, answered_{};
};
} // namespace circuit::net
