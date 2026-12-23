// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/cat.hpp>
#include <circuit/contracts/components.hpp>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {

enum class EntityKind : std::uint8_t;

// A decoded entity_data component. Only the actual entity id affects
// parent selection and spawner retargeting. Placing the egg on a surface
// also applies the supplied state, after the usual spawn choices.
struct EggData {
    EntityKind kind{};
    contracts::ComponentPatch name;
    std::int32_t age{};
    std::optional<contracts::AnimalVariant> variant;
    std::optional<std::uint8_t> color;
    std::optional<std::int32_t> egg_lay_time;
    std::uint16_t lifetime{};
    bool visible{}, persistent{}, no_ai{}, no_gravity{};
    // Absence keeps randomized defaults, including a naturally rolled
    // baby or left-handed actor. An explicit zero can override them.
    struct Creature {
        std::optional<float> health;
        std::optional<bool> left_handed, baby, pick_up, break_doors;
        std::optional<std::int32_t> pattern;
        std::optional<std::int16_t> fuse;
        std::optional<std::uint8_t> radius, power;
        std::optional<std::uint8_t> slime_size;
        std::optional<bool> can_join_raid{};
        contracts::CatProfile cat{};
        bool cat_variant{};
        bool was_on_ground{};
        std::uint8_t puff{};
        bool silent{}, invulnerable{}, glowing{}, ignited{}, powered{}, sheared{}, from_bucket{}, player_created{};
        bool operator==(const Creature&) const = default;
    } creature{};

    [[nodiscard]] static constexpr std::optional<std::uint16_t> component(std::int32_t protocol) noexcept {
        if (protocol == 769) return 47;
        if (protocol == 772) return 49;
        return {};
    }
};

} // namespace circuit::gameplay
