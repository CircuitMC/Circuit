// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/content.hpp>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::view {

std::optional<contracts::SpawnItem> item_summon(const contracts::VersionBundle& bundle,
    const protocol::ContentTables& tables, std::span<const std::string_view> arguments,
    contracts::DimensionId level = contracts::DimensionId::overworld,
    std::optional<contracts::Vec3> source = {});

} // namespace circuit::view
