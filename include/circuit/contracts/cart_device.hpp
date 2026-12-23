// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_block.hpp>
#include <cmath>
#include <cstdint>
#include <variant>

namespace circuit::contracts {
struct FurnaceCart {
    std::int16_t fuel{};
    double push_x{}, push_z{};
    // A refuel is visible in the inventory immediately. The furnace
    // flag on the entity changes at the end of its next turn.
    bool burning{};
    // A push projected onto the rail velocity retains its vertical
    // component between turns. Anvil records only the horizontal pair.
    double push_y{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(push_x) && std::isfinite(push_z) && std::isfinite(push_y) &&
               std::abs(push_x) <= 60000000. && std::abs(push_z) <= 60000000. &&
               std::abs(push_y) <= 60000000. && (!burning || fuel > 0);
    }
    bool operator==(const FurnaceCart&) const = default;
};

struct ExplosiveCart {
    std::int32_t fuse{-1};
    float power{4.f}, speed_factor{1.f};
    [[nodiscard]] bool valid() const noexcept {
        return power >= 0.f && power <= 128.f && speed_factor >= 0.f && speed_factor <= 128.f;
    }
    bool operator==(const ExplosiveCart&) const = default;
};

// The activator's refractory period advances on vehicle turns. A
// detached actor does not spend it while the level is unloaded.
struct CommandCart {
    CommandRecord program;
    std::uint8_t wait{4};
    [[nodiscard]] bool valid() const noexcept {
        return program && program->valid() && !program->automatic && !program->powered && !program->condition &&
            program->name.empty() && wait <= 4;
    }
    bool operator==(const CommandCart&) const = default;
};

using CartDevice = std::variant<std::monostate, FurnaceCart, ExplosiveCart, CommandCart>;
} // namespace circuit::contracts
