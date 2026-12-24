// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "entity_target.hpp"
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace circuit::server {
// A translated sentence about players and entities, before their display
// names are known. A nested phrase is a translation without arguments.
struct Statement {
    struct Phrase {
        std::string key;
        bool operator==(const Phrase&) const = default;
    };
    using Word = std::variant<EntityTarget, Phrase, std::string, std::int32_t, float>;
    std::string key;
    std::vector<Word> with{};
};

namespace action_reply {
[[nodiscard]] Statement killed(std::span<const EntityTarget> targets);
[[nodiscard]] Statement moved(std::span<const EntityTarget> targets, contracts::Vec3 point);
[[nodiscard]] Statement moved(std::span<const EntityTarget> targets, const EntityTarget& destination);
[[nodiscard]] Statement turned(const EntityTarget& target);
// Without an id every effect was cleared. The duration is in game ticks.
[[nodiscard]] Statement affected(std::span<const EntityTarget> targets, bool give, std::optional<std::uint8_t> id,
                                 std::int32_t duration);
// Only the changed player: a caller reads about themselves in the second person.
[[nodiscard]] Statement mode(const EntityTarget& player, bool self, std::uint8_t mode);
[[nodiscard]] Statement experience(std::span<const EntityTarget> targets, bool set, bool levels, std::int32_t amount);
[[nodiscard]] Statement experience_read(const EntityTarget& player, bool levels, std::int32_t amount);
[[nodiscard]] Statement home(std::span<const EntityTarget> targets, contracts::BlockPos point, float angle, std::string world);
[[nodiscard]] Statement block_data(contracts::BlockPos point);
[[nodiscard]] Statement world_home(contracts::BlockPos point, float angle);
} // namespace action_reply
} // namespace circuit::server
