// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "functions.hpp"

namespace circuit::server {
[[nodiscard]] std::optional<contracts::BlockPos>
container_position(std::span<const std::string_view> position, const CommandSource& source,
                   const contracts::CommandQueue& queue);

// Whether the blocks that a command reads are those of a complete tick.
[[nodiscard]] bool settled_blocks(const CommandSource& source, const contracts::CommandQueue& queue);

struct ContainerSlot {
    contracts::BlockPos position{};
    contracts::ItemStack stack{};
    std::optional<contracts::ResolveLoot> opens{};
};
// Resolve a committed container before preparing any writes. Destinations
// have a narrower set of supported block types than sources.
[[nodiscard]] std::expected<ContainerSlot, CommandSource::ItemError>
resolve_container_slot(std::span<const std::string_view> position, int slot, const CommandSource& source,
                       const contracts::CommandQueue& queue, bool destination);
} // namespace circuit::server
