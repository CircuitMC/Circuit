// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "nbt_path.hpp"
#include <circuit/gameplay/placement.hpp>

// Shared mutation rules for direct player commands and replayed
// assignments. The caller owns any diagnostic or private response.
namespace circuit::server::storage_edit {
using nbt_path::Step;
using nbt_path::Tag;
using nbt_path::Values;
enum class Operation { set, merge, insert, remove };
struct Edit {
    Operation action;
    int index{};
    Values values{};
};

struct Fault {
    enum Kind { unsupported, invalid_index, expected_list, expected_object } kind{};
    std::int32_t index{};
    Tag actual{};
};
struct Change {
    std::optional<gameplay::NumberWrite> write;
    // Array conversions can succeed without changing bytes. Conversely,
    // a failed command can create an intermediate collection.
    std::int32_t modified{};
    std::size_t missing{};
    std::optional<std::int32_t> invalid_index{};
};

[[nodiscard]] std::expected<Change, Fault> apply(const Tag&, std::span<const Step>, const Edit&, bool modern);
[[nodiscard]] std::optional<Tag> number(const contracts::StorePath&, std::int32_t result);
[[nodiscard]] std::optional<gameplay::NumberWrite> assign(const contracts::StorePath&,
    const contracts::StorageValue& current, std::int32_t result, bool modern);
} // namespace circuit::server::storage_edit
