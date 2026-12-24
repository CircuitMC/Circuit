// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::banners {
// More layers than this are not shown, and a larger record is not kept:
// either would come back in every save and every packet of its column.
inline constexpr std::size_t max_layers = 256;
inline constexpr std::size_t max_record_bytes = 1u << 20;

// The record of a placed banner; nothing when its item cannot become one.
[[nodiscard]] std::optional<contracts::Blob> place(const contracts::ComponentPatch&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);
[[nodiscard]] std::optional<contracts::ComponentPatch> collect(const contracts::Blob&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);
[[nodiscard]] std::optional<protocol::nbt::Tag> data(const contracts::Blob&, int version,
    std::optional<contracts::BlockPos> full = {});
} // namespace circuit::server::banners
