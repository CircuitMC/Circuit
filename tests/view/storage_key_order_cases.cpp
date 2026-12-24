// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/storage_order.hpp"
#include "../support/check.hpp"

namespace {
using namespace circuit;
using test::require;
using Index = std::vector<std::size_t>;

CIRCUIT_TEST("fresh summon tag and command storage keys use the same bucket order") {
    // The first twelve keys fit a 16-bucket map. 'q' and 'a' are tied
    // until the thirteenth insertion grows the fresh map to 32 buckets.
    std::vector<std::string> keys{"q", "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k"};
    require(server::storage_key_order(keys, false) == Index{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
            "tied buckets retain insertion order");
    keys.emplace_back("l");
    require(server::storage_key_order(keys, false) == Index{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0},
            "the growth threshold redistributes older keys");
    keys = {"d", "b"};
    require(server::storage_key_order(keys, false) == Index{1, 0} &&
            server::storage_key_order(keys, true) == Index{0, 1}, "a compact legacy copy starts with four buckets");
    keys = {"z-last", "a first", "abc", "甲", "repeat", "x:cmd"};
    const auto order = server::storage_key_order(keys, false);
    require(order == Index{0, 3, 2, 1, 4, 5}, "both official summon replies after duplicate removal");
    auto data = protocol::nbt::Tag::compound();
    for (const auto& key : keys) data.set(key, protocol::nbt::Tag::byte(1));
    const auto sorted = server::storage_order(data, false, false);
    for (std::size_t i = 0; i < order.size(); ++i)
        require(sorted.keys().at(i) == keys.at(order.at(i)), "command storage retains the same key order");
}
} // namespace
