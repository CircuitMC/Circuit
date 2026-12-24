// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <numeric>
#include <optional>
#include <vector>

namespace circuit::gameplay {

// Kept in the global image, independent of the lifetime of the central
// End column. A completed fight still names its last dragon. The ordered
// gateway pool is consumed from the back and must survive a seed change.
struct EndFight {
    bool needs_scan{true}, killed{}, previously_killed{};
    std::optional<entity::Uuid> dragon;
    std::optional<contracts::BlockPos> portal;
    std::vector<std::uint8_t> gateways;
    std::uint8_t audience_clock{}, crystal_clock{};
    std::uint16_t absent_ticks{};
    std::uint32_t crystals{};
    // During resummoning, UUIDs outlive local spawn order and column
    // reattachment. An imported save may need to find the four again.
    bool find_crystals{};
    std::uint16_t ritual_tick{};
    std::array<entity::Uuid, 4> offerings{};

    [[nodiscard]] bool summoning() const noexcept { return find_crystals || offerings.front() != entity::Uuid{}; }
    [[nodiscard]] static EndFight initial(std::int64_t seed) {
        EndFight fight;
        fight.gateways.resize(20);
        std::iota(fight.gateways.begin(), fight.gateways.end(), 0);
        LevelRandom rng(seed);
        for (int i = 20; i > 1; --i) std::swap(fight.gateways[i - 1], fight.gateways[rng.next_int(i)]);
        return fight;
    }

    [[nodiscard]] bool valid() const noexcept {
        if (audience_clock >= 20 || crystal_clock >= 100 || absent_ticks > 1200 ||
            gateways.size() > 20 || (dragon && *dragon == entity::Uuid{})) return false;
        if (portal && (!contracts::within_border(*portal) || portal->y < 1 || portal->y > 250 ||
            !contracts::within_border(contracts::BlockPos{portal->x - 4, portal->y, portal->z - 4}) ||
            !contracts::within_border(contracts::BlockPos{portal->x + 4, portal->y, portal->z + 4}))) return false;
        std::uint32_t seen{};
        for (auto slot : gateways) {
            if (slot >= 20 || (seen & (1U << slot))) return false;
            seen |= 1U << slot;
        }
        if (find_crystals || !summoning()) return (!find_crystals || killed) &&
            !ritual_tick && std::ranges::all_of(offerings, [](auto id) { return id == entity::Uuid{}; });
        if (!portal || !killed || needs_scan || ritual_tick > 603) return false;
        for (auto it = offerings.begin(); it != offerings.end(); ++it)
            if (*it == entity::Uuid{} || (dragon && *dragon == *it) || std::find(offerings.begin(), it, *it) != it)
                return false;
        return true;
    }
    bool operator==(const EndFight&) const = default;
};
} // namespace circuit::gameplay
