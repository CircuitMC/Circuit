// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/flat.hpp>

namespace circuit::gameplay::flat_detail {

// Index zero holds the trunk, the remaining indices are leaf distances.
using TreePalette = std::array<BlockState, 8>;
std::expected<TreePalette, std::string> tree_palette(const contracts::VersionBundle& bundle, const FlatTree& tree);

// A complete shape before filtering random corners or clipping to a column.
std::expected<FlatDecorations, std::string> tree_shape(
    const contracts::VersionBundle&, std::span<const FlatLayer>, const FlatTree&);

} // namespace circuit::gameplay::flat_detail
