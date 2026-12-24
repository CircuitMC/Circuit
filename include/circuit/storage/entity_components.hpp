// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

// The part of the check of a saved entity that needs the component codecs.
// gameplay/entity_host.hpp holds the rest.
namespace circuit::storage {
[[nodiscard]] bool valid_rocket_charge(const gameplay::FireworkRocketPayload&);
[[nodiscard]] bool valid_arrow_data(const gameplay::Entity&);
[[nodiscard]] bool canonical_name(const contracts::ComponentPatch&);
// Whether every name, projectile and rocket of the entity is in its one form.
[[nodiscard]] bool valid_components(const gameplay::Entity&);
} // namespace circuit::storage
