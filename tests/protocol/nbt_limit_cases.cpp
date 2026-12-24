// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/nbt.hpp>

namespace {
using namespace circuit::protocol;
using namespace circuit::protocol::nbt;
using circuit::test::require;

CIRCUIT_TEST("NBT size limits count list children and nested compounds independently of arrays") {
    Tag root = Tag::compound();
    root.set("array", Tag::int_array({1, 2, 3, 4, 5, 6}));
    auto& list = root.set("rows", Tag::list(TagType::compound));
    for (int i : {1, 2}) {
        auto row = Tag::compound();
        row.set("x", Tag::int_(i));
        row.set("y", Tag::int_(i));
        list.push(std::move(row));
    }
    Writer named, plain;
    write_named(named, "record", root);
    write_network(plain, root);
    const auto accept = [&](Limits limits) {
        Reader a(plain.bytes()), b(named.bytes());
        std::string label;
        const auto first = read_network(a, limits);
        const auto second = read_named(b, label, limits);
        require(first.has_value() == second.has_value(), "both NBT forms apply the same bounds");
        if (!first) {
            require(first.error() == CodecError::too_large && second.error() == CodecError::too_large, "size error");
            return false;
        }
        return !a.remaining() && !b.remaining() && *first == root && *second == root && label == "record";
    };
    require(accept({}) && accept({4, 1024, true, 9, 2}), "exact tag and field budgets");
    require(!accept({4, 1024, true, 8, 2}) && !accept({4, 1024, true, 9, 1}) &&
            !accept({4, 1024, true, 0, 2}), "one missing child, one missing field, or no root budget");
}
} // namespace
