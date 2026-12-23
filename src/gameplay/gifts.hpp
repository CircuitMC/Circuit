// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::gifts {
[[nodiscard]] contracts::Result<std::function<void()>> exchange(
    RuleContext&, const contracts::PlayerUseAnimal&, const Entity&, std::uint8_t slot, contracts::ItemStack, bool creative);
void drop(RuleContext&, const Entity&, contracts::ItemStack, contracts::Vec3 velocity = {}, double offset = .3);
std::optional<contracts::Vec3> gather(RuleContext&, EntityId);
void steer(Entity&, std::optional<contracts::Vec3>, contracts::Vec3&);
void listen(RuleContext&, contracts::BlockPos, bool music, bool stop = false, contracts::PlayerKey = {});
void receive(RuleContext&, Entity&);
bool pay(RuleContext&, EntityId, std::optional<contracts::Vec3>&);
} // namespace circuit::gameplay::detail::gifts
