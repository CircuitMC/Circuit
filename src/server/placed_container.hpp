// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server {

// Called after extracting the item's own container slots.
[[nodiscard]] std::optional<contracts::ComponentPatch> placed_container(
    const protocol::ComponentCodec&, const protocol::ComponentContext&, const contracts::ComponentPatch&);

} // namespace circuit::server
