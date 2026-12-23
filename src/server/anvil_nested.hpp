// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server::anvil::nested {

enum class Layout { indexed, dense, single, charged };
[[nodiscard]] constexpr std::size_t list_limit(Layout form) {
    return form == Layout::charged ? protocol::ComponentCodec::max_nested_stacks : 256;
}
[[nodiscard]] std::optional<Layout> layout(std::string_view key);

// A single top-level component patch shares these limits across all branches.
// Charge gaps in a sparse container too. A chain of slot 255 entries must
// not turn a short list of compounds into unbounded work.
inline constexpr std::size_t max_bytes = 1u << 20; // ComponentPatch replay limit
struct Budget {
    std::size_t slots{protocol::ComponentCodec::max_nested_stacks};
    std::size_t bytes{max_bytes};
    bool used{};
};
struct Cursor {
    Budget* budget{};
    unsigned depth{};
    bool loose_count{}; // Dense lists and use remainders allow counts above the item limit.
};

using Load = std::function<std::expected<contracts::ItemStack, std::string>(const protocol::nbt::Tag&, Cursor)>;
using Save = std::function<std::expected<void, std::string>(protocol::nbt::Tag&, const contracts::ItemStack&, Cursor)>;

struct Stacks {
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    const protocol::ComponentContext& context;

    [[nodiscard]] std::expected<protocol::Bytes, std::string> read(Layout, const protocol::nbt::Tag&, Cursor, const Load&) const;
    [[nodiscard]] std::expected<protocol::nbt::Tag, std::string> write(Layout, std::span<const std::byte>, Cursor, const Save&) const;
};

} // namespace circuit::server::anvil::nested
