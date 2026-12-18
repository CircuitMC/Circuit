// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay { struct GameData; }

namespace circuit::gameplay::adventure {

// The permission on the actual held stack for the clicked support or
// break target. The caller checks player mode, reach and world access.
// A predicate without a block set applies to any block in the release.
// An explicit set or resolved tag may narrow it. Property constraints
// must all match, including presence even when a range has no bounds.
// On 772 an empty NBT compound requires a registered block entity.
// A single exact damage matcher leaves the other conditions intact.
// A well-formed clause that needs unavailable block entity data cannot
// match. Unknown encodings and incomplete clauses invalidate the whole item
// permission, including any earlier matches.
[[nodiscard]] bool can_place_on(const contracts::VersionBundle& version, const contracts::ItemStack& held, BlockState clicked,
                            const GameData* data = nullptr);
[[nodiscard]] bool can_break(const contracts::VersionBundle& version, const contracts::ItemStack& held, BlockState target,
                         const GameData* data = nullptr);

} // namespace circuit::gameplay::adventure
