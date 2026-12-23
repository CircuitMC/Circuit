// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace circuit::gameplay {
enum class RaidStatus : std::uint8_t { ongoing, victory, loss, stopped };

struct RaidMember {
    contracts::PlayerKey uuid{};
    float health{};
    std::uint8_t wave{};
    bool operator==(const RaidMember&) const = default;
};

struct Raid {
    std::int32_t id{};
    contracts::BlockPos center{};
    std::optional<contracts::BlockPos> spawn{};
    std::int64_t ticks{};
    std::uint16_t cooldown{300}, post{}, celebration{};
    std::uint8_t omen{}, groups{}, waves{};
    RaidStatus status{};
    bool started{}, active{true};
    float total{};
    std::vector<contracts::PlayerKey> heroes;
    std::vector<RaidMember> members;

    [[nodiscard]] bool extra() const { return omen > 1; }
    [[nodiscard]] unsigned limit() const { return waves + unsigned(extra()); }
    [[nodiscard]] bool valid() const;
    bool operator==(const Raid&) const = default;
};

struct RaidLevel {
    std::int32_t last_id{1}, clock{};
    std::vector<Raid> events;
    [[nodiscard]] bool empty() const { return last_id == 1 && !clock && events.empty(); }
    bool operator==(const RaidLevel&) const = default;
};

struct RaidMark {
    contracts::PlayerKey player{};
    contracts::BlockPos origin{};
    contracts::DimensionId dimension{};
    bool operator==(const RaidMark&) const = default;
};

struct RaidState {
    std::array<RaidLevel, 2> levels{};
    std::vector<RaidMark> marks;
    [[nodiscard]] bool empty() const { return levels[0].empty() && levels[1].empty() && marks.empty(); }
    [[nodiscard]] bool valid() const;
    bool operator==(const RaidState&) const = default;
};
} // namespace circuit::gameplay
