// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>

namespace circuit::server {

// Anvil and command adapters supply their existing component codec. A
// template containing plain items can use the three-argument overload.
using TrialReadItem = std::function<std::optional<contracts::ItemStack>(const protocol::nbt::Tag&)>;
using TrialWriteItem = std::function<std::optional<protocol::nbt::Tag>(const contracts::ItemStack&)>;
[[nodiscard]] std::optional<gameplay::BlockEntity> read_trial_cell(
    const contracts::VersionBundle&, const protocol::nbt::Tag&, gameplay::BlockState);
[[nodiscard]] std::optional<gameplay::BlockEntity> read_trial_cell(
    const contracts::VersionBundle&, const protocol::nbt::Tag&, gameplay::BlockState, const TrialReadItem&);
[[nodiscard]] std::optional<contracts::trial::Config> read_trial_config(const protocol::nbt::Tag&);

// A data query has the saved record, without the phase used for display.
[[nodiscard]] std::optional<protocol::nbt::Tag> save_trial_cell(
    const contracts::trial::Record&, const TrialWriteItem&);

// The caller adds coordinates and the id for saved block entities.
// Client updates contain only the display data for the current phase.
[[nodiscard]] std::optional<protocol::nbt::Tag> write_trial_cell(
    const contracts::trial::Record&, gameplay::BlockState, bool client, const TrialWriteItem& = {});

} // namespace circuit::server
