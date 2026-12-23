// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace circuit::server::jigsaw {
// Store one slot per source, including when several sections share
// an origin. Consume the sections of each source in saved child order.
template<class Slice> void order_slices(std::span<Slice> group) {
    if (group.size() < 2) return;
    std::ranges::sort(group, {}, [](const Slice& s) {
        return std::tuple{s.owner.x, s.owner.z, s.section};
    });
    std::array<std::span<Slice>, 33> slots{};
    auto tail = group;
    unsigned owners{};
    while (!tail.empty()) {
        if (++owners > 24) throw std::invalid_argument("excessive overlapping structure starts");
        const auto pos = tail.front().owner;
        const auto other = std::ranges::find_if(tail, [pos](const auto& s) { return s.owner != pos; });
        const auto n = static_cast<std::size_t>(other - tail.begin());
        const auto word = (static_cast<std::uint64_t>(pos.z) << 32) | static_cast<std::uint32_t>(pos.x);
        auto mixed = word * 0x9e3779b97f4a7c15ULL;
        mixed ^= mixed >> 32;
        mixed ^= mixed >> 16;
        unsigned index = word ? static_cast<unsigned>(mixed & 31) : 32;
        while (!slots[index].empty()) index = (index + 1) & 31;
        slots[index] = tail.first(n);
        tail = tail.subspan(n);
    }
    std::vector<Slice> sorted;
    sorted.reserve(group.size());
    for (auto i = slots.rbegin(); i != slots.rend(); ++i)
        for (auto& piece : *i) sorted.push_back(std::move(piece));
    std::ranges::move(sorted, group.begin());
}
} // namespace circuit::server::jigsaw
