// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail {

// One ordinary neighbor chain. Wire levels and shapes can change while
// the sources and positions feeding each wire stay the same. Each of the
// four sides can contribute a wire on this level and one on a step.
struct WireInputs {
    struct Entry {
        BlockPos pos;
        std::array<BlockPos, 8> wires;
        std::uint8_t count{}, external{};
    };
    std::array<Entry, 32> entries;
    std::uint32_t occupied{};

    void update(RuleContext& ctx, BlockPos pos, BlockState wire);
};
} // namespace circuit::gameplay::detail
