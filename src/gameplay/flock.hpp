// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::flight {
constexpr bool winged(EntityKind kind) {
    return kind == EntityKind::bat || kind == EntityKind::parrot || kind == EntityKind::bee;
}
void steer(RuleContext&, Entity&, contracts::Vec3&, bool water, std::optional<contracts::Vec3>);
void on_shoulders(RuleContext&, PlayerInventory&);
void chatter(RuleContext&, Entity& parrot);
} // namespace circuit::gameplay::detail::flight
