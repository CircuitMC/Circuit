// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <optional>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::contracts {

inline constexpr std::size_t max_projectile_tags = 1024;
inline constexpr std::size_t max_projectile_tag_bytes = 1U << 20;
inline constexpr std::size_t max_projectile_tag_string = UINT16_MAX;
[[nodiscard]] bool valid_projectile_tags(std::span<const std::string>) noexcept;

// The six faces use the direction ordinals. A seventh value
// represents the absence of a current leg, including free fall.
struct BulletGuidance {
    PlayerKey target{};
    Vec3 delta{};
    std::int32_t steps{};
    std::uint8_t direction{6};
    [[nodiscard]] bool valid() const noexcept {
        return direction <= 6 && steps >= 0 && std::abs(delta.x) <= 64. &&
               std::abs(delta.y) <= 64. && std::abs(delta.z) <= 64.;
    }
    bool operator==(const BulletGuidance&) const = default;
};

// Tag 110 carries an explicit, ownerless throw. A normalized stack
// always names the actual item, even when it has no component patch.
struct ProjectileSummon {
    ItemStack item{};
    float yaw{}, pitch{};
    bool on_ground{}, launched{}, left_owner{};
    std::vector<std::string> tags{};

    // Tag 112 extends the common prefix for arrows, tridents and
    // rockets. Each kind admits only its own fields. Values unused by
    // the kind must keep their defaults even when replaying a log.
    struct Flight {
        ItemStack weapon{};
        double damage{2.0};
        std::int32_t duration{200};
        std::int32_t life{}, lifetime{};
        std::int16_t fire{};
        std::uint8_t pickup{}, shake{};
        bool critical{}, in_ground{}, dealt_damage{}, angled{};
        bool operator==(const Flight&) const = default;
    };
    std::optional<Flight> flight{};

    // Tags 159..161 and 190..191 share the position, rotation, item and ordered tags.
    // Owner names a persistent UUID, whether a player or another entity.
    struct Directional {
        std::uint64_t owner_high{}, owner_low{};
        double acceleration{.1};
        std::int16_t fire{};
        std::uint8_t power{};
        bool silent{}, invulnerable{}, no_gravity{}, glowing{};
        BulletGuidance guidance{};
        bool operator==(const Directional&) const = default;
    };
    std::optional<Directional> directional{};
    // Tag 201 also covers cross-carried potion items on protocol 772.
    bool lingering{};

    [[nodiscard]] bool valid(std::string_view type) const noexcept;
    bool operator==(const ProjectileSummon&) const = default;
};

} // namespace circuit::contracts
