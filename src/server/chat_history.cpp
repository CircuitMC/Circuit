// SPDX-License-Identifier: AGPL-3.0-only
#include "signed_chat.hpp"
#include <algorithm>

namespace circuit::server::signed_chat {

bool History::deliver(const Reference& signature) {
    if (!signature) return true;
    if (!entries_.empty() && entries_.back().signature && *entries_.back().signature == *signature) return true;
    if (entries_.size() >= 4096) return false;
    entries_.push_back({signature, false});
    return true;
}

bool History::advance(std::int32_t count) {
    if (count < 0 || static_cast<std::size_t>(count) > entries_.size() - window) return false;
    while (count-- > 0) entries_.pop_front();
    return true;
}

std::uint8_t History::checksum(std::span<const Reference> seen) {
    // The wire carries only the low byte of the nested list hashes.
    std::uint8_t value = 1;
    for (const auto& previous : seen) {
        std::uint8_t item = 1;
        for (const auto b : *previous) item = static_cast<std::uint8_t>(31 * item + std::to_integer<unsigned>(b));
        value = static_cast<std::uint8_t>(31 * value + item);
    }
    return value ? value : 1;
}

std::optional<std::vector<Reference>> History::apply(Acknowledgement ack) {
    if ((ack.mask >> window) || ack.offset < 0 ||
        static_cast<std::size_t>(ack.offset) > entries_.size() - window) return {};
    std::vector<Reference> result;
    for (std::size_t i = 0; i < window; ++i) {
        const auto& entry = entries_[ack.offset + i];
        if ((ack.mask >> i) & 1U) {
            if (!entry.signature) return {};
            result.push_back(entry.signature);
        } else if (entry.confirmed) return {};
    }
    if (ack.checksum && ack.checksum != checksum(result)) return {};
    // Validate the complete window before discarding any old positions.
    if (!advance(ack.offset)) return {};
    for (std::size_t i = 0; i < window; ++i) {
        auto& entry = entries_[i];
        if ((ack.mask >> i) & 1U) entry.confirmed = true;
        else entry.signature.reset();
    }
    return result;
}
} // namespace circuit::server::signed_chat
