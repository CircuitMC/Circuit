// SPDX-License-Identifier: AGPL-3.0-only
#include "storage_order.hpp"
#include <algorithm>
#include <bit>
#include <numeric>

namespace circuit::server {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace {
// Command storage uses the iteration order of the observed Java string
// map. Equal buckets retain their original insertion order. The hash
// consumes UTF-16 units, including both halves of a non-BMP character.
std::uint32_t field_hash(std::string_view key) {
    std::uint32_t hash{};
    const auto bytes = protocol::nbt::to_modified_utf8(key);
    for (std::size_t i = 0; i < bytes.size();) {
        const auto c = static_cast<unsigned char>(bytes[i++]);
        auto unit = c < 128 ? c : c < 224 ? c & 31u : c & 15u;
        for (int n = c < 128 ? 0 : c < 224 ? 1 : 2; n; --n) unit = (unit << 6) | (bytes[i++] & 63u);
        hash = 31u * hash + unit;
    }
    return hash ^ (hash >> 16);
}
} // namespace

std::vector<std::size_t> storage_key_order(std::span<const std::string> keys, bool compact) {
    // 769 copies allocate from the number of entries. A newly created
    // target, a disk read and 772 copies start with the ordinary 16 slots.
    const auto capacity = std::bit_ceil(std::max<std::size_t>(compact ? 2 : 16, (4 * keys.size() + 2) / 3));
    std::vector<std::size_t> buckets;
    for (const auto& key : keys) buckets.push_back(field_hash(key) & (capacity - 1));
    std::vector<std::size_t> order(buckets.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) { return buckets[a] < buckets[b]; });
    return order;
}

Tag storage_order(const Tag& value, bool compact, bool recursive) {
    if (value.type() == TagType::list && recursive) {
        auto result = Tag::list(value.element());
        for (const auto& item : value.items()) result.push(storage_order(item, compact));
        return result;
    }
    if (value.type() != TagType::compound) return value;
    auto result = Tag::compound();
    for (auto i : storage_key_order(value.keys(), compact))
        result.set(value.keys()[i], recursive ? storage_order(value.items()[i], compact) : value.items()[i]);
    return result;
}

} // namespace circuit::server
