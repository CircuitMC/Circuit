// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// The blocks of the items that the shared placement rules (placement.cpp) do
// not know, under the newest rule set (block_items.cpp).
#include "internal.hpp"
#include <array>
#include <functional>
#include <optional>
#include <string_view>

namespace circuit::gameplay::detail::block_items {

// The block an item places, by registry names: its own, but for seeds,
// berries and the like; empty for an item that only shares a block's name.
std::string_view block_name(std::string_view item);

// The directions by how near they are to the player's view, the nearest first.
std::array<Direction, 6> by_view(RuleContext& ctx, const contracts::PlayerUse& use);

// The first of a block's forms that stands: `form(d)` is the one that holds on
// the block toward `d`, if it has one and it can stay. A block put beside the
// clicked one tries that one first, and then, as a block put into the clicked
// cell does at once, the directions by the player's view.
std::optional<BlockState> toward_support(RuleContext& ctx, const contracts::PlayerUse& use, BlockPos target,
                                         const std::function<std::optional<BlockState>(Direction)>& form);

// Whether a block put into a cell that holds `here` is waterlogged; whether
// water fills the cell, be it a source or water that falls.
bool in_water(BlockState here);
bool full_water(BlockState here);

// Whether a click with the item of `block` goes into a cell that holds `here`,
// a block of the same kind: another face of lichen or a vine, a leaf more.
bool joins(std::uint32_t block, BlockState here, const contracts::PlayerUse& use);

// Whether a click on a block can put `block` down; whether several of it go
// into one cell.
bool known(std::uint32_t block);
bool piled(std::uint32_t block);
// The state that goes into `target`; nullopt when the block cannot stand there.
std::optional<BlockState> placed(RuleContext& ctx, std::uint32_t block, const contracts::PlayerUse& use, BlockPos target);

// A redstone torch, lever or button, `s` as put on the clicked face: the one
// that holds by the player's view.
std::optional<BlockState> mounted(RuleContext& ctx, BlockState s, const contracts::PlayerUse& use, BlockPos target);

// After a pale moss carpet was put down: the wall above it, if it draws one.
void raise_carpet(RuleContext& ctx, BlockPos pos);

} // namespace circuit::gameplay::detail::block_items
