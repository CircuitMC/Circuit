// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/spawn_eggs.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server {

[[nodiscard]] std::optional<gameplay::EggData> egg_data(const protocol::ComponentCodec&,
                                                       const protocol::ComponentContext&,
                                                       const contracts::ComponentPatch&);

} // namespace circuit::server
