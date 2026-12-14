// SPDX-License-Identifier: AGPL-3.0-only
#include "connection_ids.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <stdexcept>

namespace circuit::net {
namespace {
// Between listeners each entry holds its last issued generation. The
// maximum marks both a live owner and a permanently exhausted number.
constexpr auto unavailable = std::numeric_limits<std::uint32_t>::max();
constexpr auto reactor_count = std::numeric_limits<std::uint16_t>::max() + 1u;
std::array<std::atomic<std::uint32_t>, reactor_count> generations{};

// Retire a slot permanently before a stale handle could become current.
constexpr std::optional<ConnId> successor(ConnId id) {
    if (id.generation == unavailable) return std::nullopt;
    ++id.generation;
    return id;
}
static_assert(!successor({0, 1, unavailable}));
} // namespace

ConnectionIds::ConnectionIds(std::optional<std::uint16_t> requested) {
    const unsigned begin = requested.value_or(0);
    const unsigned end = requested ? begin + 1 : reactor_count;
    for (auto i = begin; i < end; ++i) {
        const auto prior = generations[i].exchange(unavailable);
        if (prior == unavailable) continue;
        reactor_ = static_cast<std::uint16_t>(i);
        highest_generation_ = prior;
        first_generation_ = prior + 1;
        return;
    }
    if (requested) throw std::invalid_argument("reactor number in use or exhausted");
    throw std::length_error("no available reactor number");
}

ConnectionIds::~ConnectionIds() {
    // A previous listener's leaves may still be in the shared inbox.
    generations[reactor_].store(highest_generation_);
}

std::optional<ConnId> ConnectionIds::acquire() {
    ConnId id;
    if (!free_.empty()) {
        id = free_.back();
        free_.pop_back();
    } else {
        if (!next_slot_) return std::nullopt;
        id = {reactor_, next_slot_++, first_generation_};
    }
    highest_generation_ = std::max(highest_generation_, id.generation);
    return id;
}

void ConnectionIds::release(ConnId id) {
    if (auto next = successor(id)) free_.push_back(*next);
}

} // namespace circuit::net
