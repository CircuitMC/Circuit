// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/equippable.hpp>
#include <string>

namespace circuit::contracts {

// The sound views refer to immutable bytes retained by source. A copy of
// this object is safe to keep after an inventory edit or a pack reload.
struct Instrument {
    EquipSoundHolder sound;
    std::int32_t duration{}; // ticks
    float range{};
    ComponentPatch source;
};

struct UseCooldown {
    float seconds{};
    std::string group; // Empty selects the item's own resource key.
};

[[nodiscard]] bool has_instrument(const ComponentPatch&) noexcept;
[[nodiscard]] bool removes_instrument(const ComponentPatch&) noexcept;
[[nodiscard]] bool removes_use_cooldown(const ComponentPatch&) noexcept;
[[nodiscard]] std::optional<UseCooldown> use_cooldown(const ComponentPatch&);
[[nodiscard]] std::optional<UseCooldown> use_cooldown_value(std::span<const std::byte>);

// Decode one sound holder, advancing the span on success. Its views
// borrow the original span. An instrument retains that span's owner.
[[nodiscard]] std::optional<EquipSoundHolder> item_sound(std::int32_t protocol, std::span<const std::byte>& in) noexcept;

} // namespace circuit::contracts
