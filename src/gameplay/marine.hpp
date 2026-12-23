// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail::marine {
using contracts::Vec3;
constexpr bool swimmer(EntityKind kind) {
    return kind == EntityKind::squid || kind == EntityKind::glow_squid || kind == EntityKind::dolphin ||
           bucket_amphibian(kind) || kind == EntityKind::turtle || kind == EntityKind::frog;
}
[[nodiscard]] bool glides(EntityKind kind, bool wet);
void steer(RuleContext&, Entity&, Vec3&, bool wet, std::optional<Vec3> goal);
[[nodiscard]] std::optional<Vec3> hunt(RuleContext&, Entity&);
void attacked(Entity& body, float lost);
bool bite(RuleContext&, const Entity& source, const Entity& target, float points);
} // namespace circuit::gameplay::detail::marine
