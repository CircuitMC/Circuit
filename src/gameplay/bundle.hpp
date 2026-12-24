// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/gameplay/bundle.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::bundle {

using contracts::BundleUse;

struct Change {
    ItemStack bag;
    ItemStack other;
    BundleUse action;
};

[[nodiscard]] std::optional<Change> edit(RuleContext&, const ItemStack& bag, const ItemStack& other, std::int32_t index);
void feedback(RuleContext&, contracts::PlayerKey, BundleUse);
[[nodiscard]] contracts::Result<std::function<void()>> drop(RuleContext&, const contracts::DropItem&, const PlayerInventory&);

} // namespace circuit::gameplay::detail::bundle
