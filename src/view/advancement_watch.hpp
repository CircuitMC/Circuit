// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <optional>

namespace circuit::view {

// What the triggers of continuing movements compare against: where a
// player's fall, levitation or ride over lava began. Kept with the
// connection, from the published states of successive ticks.
struct CriterionWatch {
    struct Since {
        contracts::DimensionId dimension{contracts::DimensionId::overworld};
        contracts::Vec3 position{};
        contracts::Tick tick{};
    };
    std::optional<Since> fall{}, levitation{}, lava{};
    std::optional<contracts::Vec3> nether_entry{};
    contracts::Vec3 last{}; // the position before this tick's
    contracts::EntityId vehicle{};
    bool primed{}; // a state was seen: entering the world is no change
};

} // namespace circuit::view
