// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <optional>
#include <string>
#include <vector>

namespace circuit::gameplay {

// Transient observations of committed actions, retained across a frozen
// prefix until completion of that simulation tick. Nothing here grants a
// reward directly. The named result and its clock enter the normal log.
struct Criterion {
    // Views refer only to literals or entries of the static type table.
    std::string_view trigger;
    std::string_view type{};
    std::optional<contracts::BlockPos> at{};
    contracts::ItemStack stack{};
    contracts::PlayerKey player{};
    contracts::DimensionId dimension{contracts::DimensionId::overworld};
    std::optional<contracts::Vec3> target{};
    std::optional<bool> baby{};
    std::string_view variant{};
    std::string_view direct{};
    std::string_view damage{};
    std::optional<float> dealt{}, taken{};
    bool blocked{};
    contracts::ItemStack weapon{};
    std::string id{};
    std::vector<contracts::ItemStack> ingredients{};
    std::optional<std::int32_t> value{};
    std::optional<std::uint32_t> block_state{};
    bool operator==(const Criterion&) const = default;
};

} // namespace circuit::gameplay
