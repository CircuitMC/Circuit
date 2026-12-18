// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/bossbar_order.hpp>
#include <algorithm>
#include <array>
#include <format>

namespace circuit::test {
namespace {
using gameplay::BossOrder;

struct Keys {
    std::vector<std::string_view> sorted;
    BossOrder order;

    void add(std::string_view id) {
        order = order.inserted(sorted, id).value();
        sorted.insert(std::ranges::lower_bound(sorted, id), id);
        require(order.valid(sorted), "insertion left a valid permutation");
    }
    void remove(std::string_view id) {
        order = order.removed(sorted, id).value();
        sorted.erase(std::ranges::lower_bound(sorted, id));
        require(order.valid(sorted), "removal left a valid permutation");
    }
    std::vector<std::string_view> display() const {
        std::vector<std::string_view> result;
        for (const auto rank : order.ranks) result.push_back(sorted.at(rank));
        return result;
    }
};

CIRCUIT_TEST("boss bar order retains equal hash keys until a successful removal and fresh creation") {
    Keys table;
    table.add("circuit:c1");
    table.add("circuit:ao");
    const auto first = table.order;
    require(first.ranks == std::vector<std::uint8_t>{1, 0}, "insertion breaks a complete hash tie");
    require(!first.inserted(table.sorted, "circuit:ao") && !first.removed(table.sorted, "circuit:missing") &&
            !first.inserted(table.sorted, "BAD:ID"), "invalid edits have no successor");
    table.remove("circuit:c1");
    table.add("circuit:c1");
    require(table.order.ranks == std::vector<std::uint8_t>{0, 1} &&
            BossOrder::canonical(table.sorted) == table.order, "the recreated key follows its peer");
    table.remove("circuit:ao");
    table.add("circuit:ao");
    require(table.order == first, "both tie orders are legitimate for the same key set");
}

CIRCUIT_TEST("boss bar order preserves expansion history across the last removal") {
    std::vector<std::string> ids{"circuit:c1", "circuit:ao", "lane:clock", "minecraft:time", "lane:world/day",
                                 "alternate:long_id", "minecraft:clock_stamp", "test:timer"};
    for (unsigned i = 8; i < 128; ++i) ids.push_back(std::format("progress:{:03}", i));
    Keys table;
    for (std::size_t n = 1; n <= ids.size(); ++n) {
        table.add(ids[n - 1]);
        const auto bits = n <= 12 ? 4 : n <= 24 ? 5 : n <= 48 ? 6 : n <= 96 ? 7 : 8;
        require(table.order.bucket_bits == bits, "growth boundary");
        if (n == 8) require(table.display() == std::vector<std::string_view>{
            ids[0], ids[1], ids[6], ids[7], ids[2], ids[3], ids[4], ids[5]}, "first eight labels");
    }
    // Both protocols returned this permutation of the original command indices.
    constexpr std::array<unsigned, 128> visible{
        56, 57, 58, 59, 52, 53, 54, 55, 60, 61, 62, 67, 100, 68, 101, 69,
        102, 103, 63, 6, 64, 65, 66, 108, 109, 104, 105, 106, 107, 70, 71, 72,
        73, 34, 35, 36, 37, 30, 31, 32, 3, 33, 38, 39, 40, 45, 46, 47,
        48, 41, 42, 43, 2, 44, 49, 50, 51, 12, 13, 14, 15, 96, 97, 10,
        98, 11, 99, 16, 17, 18, 19, 5, 23, 24, 25, 26, 20, 21, 22, 27,
        28, 29, 78, 111, 79, 112, 113, 114, 74, 75, 76, 77, 110, 4, 119, 115,
        116, 117, 118, 0, 1, 7, 81, 82, 83, 84, 80, 89, 122, 123, 124, 125,
        85, 86, 87, 120, 88, 121, 9, 126, 127, 8, 92, 93, 94, 95, 90, 91};
    const auto display = table.display();
    for (std::size_t i = 0; i < visible.size(); ++i)
        require(display.at(i) == ids[visible[i]], "full order after four growth boundaries");
    require(!table.order.inserted(table.sorted, "progress:128"), "local capacity");
    auto low = table.order;
    low.bucket_bits = 7;
    require(!low.valid(table.sorted), "not enough buckets");
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) table.remove(*it);
    require(table.order.ranks.empty() && table.order.bucket_bits == 8, "deleting all retains capacity");
    for (std::size_t i = 0; i < 8; ++i) table.add(ids[i]);
    require(table.display() == std::vector<std::string_view>{
        ids[6], ids[3], ids[2], ids[5], ids[4], ids[0], ids[1], ids[7]}, "same eight in the expanded table");
}

CIRCUIT_TEST("boss bar order validation rejects malformed tables and out of order buckets") {
    const std::array<std::string_view, 2> keys{"circuit:c1", "lane:clock"};
    const std::array<std::string_view, 2> reversed{keys[1], keys[0]}, repeated{keys[0], keys[0]};
    const std::array<std::string_view, 1> invalid{"broken"};
    const auto canonical = BossOrder::canonical(keys);
    require(canonical && canonical->valid(keys) && !BossOrder::canonical(reversed) &&
            !BossOrder::canonical(repeated) && !BossOrder::canonical(invalid), "canonical ids only");
    for (const auto& bad : {BossOrder{3, {0, 1}}, BossOrder{255, {0, 1}}, BossOrder{4, {1}},
                            BossOrder{4, {0, 0}}, BossOrder{4, {1, 0}}, BossOrder{4, {0, 2}}}) {
        require(!bad.valid(keys) && !bad.removed(keys, keys[0]) && !bad.inserted(keys, "lane:extra"),
                "reject malformed input without repairing it");
    }
}
} // namespace
} // namespace circuit::test
