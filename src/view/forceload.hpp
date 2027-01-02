// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/forced_chunks.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/contracts/version.hpp>

namespace circuit::view {
[[nodiscard]] bool valid_forceload(std::string_view);
[[nodiscard]] bool plan_forceload(runtime::ForcedChunks&, contracts::CommandQueue&, const contracts::VersionBundle&,
                                  contracts::DimensionId, contracts::Vec3, std::string_view, protocol::nbt::Tag& reply,
                                  std::int32_t& result);
} // namespace circuit::view
