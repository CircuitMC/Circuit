// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/gameplay/criterion.hpp>
#include <optional>
#include <utility>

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
    // An explosion that threw the player up, until they come down.
    std::optional<std::pair<gameplay::Criterion, contracts::Tick>> knock{};
    contracts::Vec3 last{}; // the position before this tick's
    contracts::EntityId vehicle{};
    bool primed{}; // a state was seen: entering the world is no change
};

} // namespace circuit::view
