// SPDX-License-Identifier: AGPL-3.0-only
#include "dust.hpp"
#include <algorithm>
#include <numeric>

namespace circuit::gameplay::detail {
namespace {
std::uint32_t bucket_of(BlockPos p, std::size_t buckets) {
    // 32-bit wrap-around arithmetic: (y + z * 31) * 31 + x.
    const auto y = static_cast<std::uint32_t>(p.y), z = static_cast<std::uint32_t>(p.z), x = static_cast<std::uint32_t>(p.x);
    const auto h = (y + z * 31U) * 31U + x;
    return (h ^ (h >> 16)) & static_cast<std::uint32_t>(buckets - 1);
}
} // namespace

std::array<BlockPos, 7> dust::power_order(BlockPos pos) {
    // Seven insertions never grow the initial table. Insert after ties.
    std::array<BlockPos, 7> out{pos};
    std::array<std::uint32_t, 7> buckets{bucket_of(pos, 16)};
    std::size_t count = 1;
    for (auto d : contracts::all_directions) {
        const auto p = pos.relative(d);
        const auto key = bucket_of(p, 16);
        auto i = count++;
        while (i && buckets[i - 1] > key) {
            out[i] = out[i - 1];
            buckets[i] = buckets[i - 1];
            --i;
        }
        out[i] = p;
        buckets[i] = key;
    }
    return out;
}

std::vector<BlockPos> hash_order(std::span<const BlockPos> positions, std::size_t inserted) {
    std::size_t buckets = 16;
    while (inserted * 4 > buckets * 3) buckets *= 2;
    std::vector<std::size_t> index(positions.size());
    std::iota(index.begin(), index.end(), 0);
    const auto bucket = [&](std::size_t i) { return bucket_of(positions[i], buckets); };
    std::ranges::stable_sort(index, {}, bucket);
    std::vector<BlockPos> out;
    out.reserve(positions.size());
    for (const auto i : index) out.push_back(positions[i]);
    return out;
}

} // namespace circuit::gameplay::detail
