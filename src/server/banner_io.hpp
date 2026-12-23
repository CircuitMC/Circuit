// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::banners {
[[nodiscard]] std::optional<contracts::Blob> place(const contracts::ComponentPatch&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);
[[nodiscard]] std::optional<contracts::ComponentPatch> collect(const contracts::Blob&,
    const protocol::ComponentCodec&, const protocol::ComponentContext&);
[[nodiscard]] std::optional<protocol::nbt::Tag> data(const contracts::Blob&, int version,
    std::optional<contracts::BlockPos> full = {});
} // namespace circuit::server::banners
