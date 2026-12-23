// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_resource.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::server::banners {
bool valid(const protocol::nbt::Tag& block, int version);
contracts::ItemStack captain(const contracts::VersionBundle&, const data::DataPacks&,
                             const protocol::ComponentCodec&, const protocol::ComponentContext&);
} // namespace circuit::server::banners
