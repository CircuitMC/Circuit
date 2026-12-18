// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/flat.hpp>

namespace circuit::server {

// Resolve only the explicitly selected biome and its two feature
// references. Unsupported decoration stacks must not become bare terrain.
std::expected<gameplay::FlatTree, std::string> read_flat_tree(const data::DataPacks& packs, std::string_view biome);

} // namespace circuit::server
