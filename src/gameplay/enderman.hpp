// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail::enderman {

// Return the standing position without moving anything. Missing chunks,
// fluid, protruding shapes and the full 2.9-block height all matter.
[[nodiscard]] std::optional<Vec3> destination(RuleContext&, Vec3 probe);
[[nodiscard]] bool teleport(RuleContext&, EntityId, std::optional<Vec3> toward = {});
// Even a failed escape prevents projectile damage. A successful one
// leaves the weapon moving forward from the contact point.
enum class Dodge { ordinary, stopped, escaped };
[[nodiscard]] Dodge projectile(RuleContext&, EntityId);

} // namespace circuit::gameplay::detail::enderman
