// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <memory>
#include <optional>
#include <string_view>

namespace circuit::server {
class Wire;
struct PreparedSummon {
    contracts::BlockPos block{};
    std::shared_ptr<const contracts::CommandBody> body;
    // Instead of a body, when the data is more than its rules can read.
    std::optional<contracts::SummonData> data{};
};

// Parse against the resolved execute frame. Nothing in the returned
// command borrows a view of the command line or a live wire codec.
[[nodiscard]] PreparedSummon prepare_summon(const contracts::VersionBundle&, const Wire&,
    std::string_view line, contracts::DimensionId, contracts::Vec3 source);
} // namespace circuit::server
