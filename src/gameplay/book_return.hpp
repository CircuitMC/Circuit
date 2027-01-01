// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail {
// Leave the book in place if the inventory cannot take it and there is
// nowhere to drop the rest. Imported slots can hold more than one book.
inline bool can_return_book(RuleContext& ctx, const PlayerInventory& inv, const ItemStack& book, std::uint8_t hand) {
    if (ctx.bundle().rules->id != contracts::portal_rules ||
        (ctx.presence_of(inv.player) && ctx.final_ids() && ctx.can_spawn_linked(1))) return true;
    if (book.count == 1) return player_has_room(inv, book, hand);
    PlayerInventory preview;
    preview.slots = inv.slots;
    return add_unrecorded(preview, book, hand).empty();
}
} // namespace circuit::gameplay::detail
