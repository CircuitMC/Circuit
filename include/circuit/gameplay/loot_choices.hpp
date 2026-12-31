// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace circuit::gameplay::loot {

// Both block and reward pools expand their entries in declaration order.
// A failed sequence keeps its earlier tickets. An empty entry can win.
template<class Entry, class Failure>
class Choices {
public:
    template<class Random, class Eligible>
    const Entry* pick(const std::vector<Entry>& entries, float luck, Random& random, Eligible eligible) {
        tickets_.clear();
        total_ = 0;
        for (const auto& e : entries) expand(e, luck, eligible);
        if (tickets_.empty()) return nullptr;
        if (tickets_.size() == 1) return tickets_.front().first;
        const auto n = random.next_int(total_);
        for (const auto& [e, limit] : tickets_) if (n < limit) return e;
        throw Failure{};
    }

private:
    template<class Eligible>
    bool expand(const Entry& e, float luck, Eligible& eligible) {
        if (!eligible(e)) return false;
        using Kind = typename Entry::Kind;
        switch (e.kind) {
        case Kind::alternatives:
            for (const auto& child : e.children) if (expand(child, luck, eligible)) return true;
            return false;
        case Kind::group:
            for (const auto& child : e.children) expand(child, luck, eligible);
            return true;
        case Kind::sequence:
            for (const auto& child : e.children) if (!expand(child, luck, eligible)) return false;
            return true;
        default:
            const float weight = std::floor(e.weight + e.quality * luck);
            if (weight > 0) {
                if (static_cast<double>(weight) > INT32_MAX - total_) throw Failure{};
                total_ += static_cast<int>(weight);
                tickets_.emplace_back(&e, total_);
            }
            return true;
        }
    }

    std::vector<std::pair<const Entry*, int>> tickets_;
    int total_{};
};

} // namespace circuit::gameplay::loot
