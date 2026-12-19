// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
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

    [[nodiscard]] static constexpr std::optional<std::uint16_t> component(std::int32_t protocol) noexcept {
        if (protocol == 769) return 47;
        if (protocol == 772) return 49;
        return {};
    }
};

} // namespace circuit::gameplay
