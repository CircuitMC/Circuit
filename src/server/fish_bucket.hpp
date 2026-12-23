// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::gameplay { struct GameData; }

namespace circuit::server {
// The codec belongs to the static per-release component tables.
void install_fish_buckets(gameplay::GameData&, const protocol::ComponentCodec&, protocol::ComponentContext);
} // namespace circuit::server
