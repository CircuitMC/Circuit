// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/components.hpp>
#include <string_view>

namespace circuit::contracts {

// Raw slot ids in the equippable component, as observed on stacks given by
// both servers. The set_equipment packet uses a different slot order.
enum class EquipSlot : std::uint8_t { mainhand, feet, legs, chest, head, offhand, body, saddle };

// All spans and string views below borrow the component's immutable bytes.
// Keep the originating patch (or a copy of it) alive while using them.
struct EquipSoundHolder {
    std::int32_t id{-1}; // Zero-based registry id, or -1 for an inline sound.
    std::string_view name;
    std::optional<float> range;
    std::span<const std::byte> bytes; // The complete holder, including its discriminator.
};

struct EquipEntitySet {
    std::span<const std::byte> bytes; // Empty if unrestricted, otherwise the complete holder set.
    std::string_view tag;              // Without '#'. A tag needs the world's registry to resolve.
    [[nodiscard]] std::optional<bool> allows(std::int32_t registry_id) const noexcept;
    // Player ids in the two pinned entity registries. A tag or an unknown
    // protocol cannot be resolved from the component alone.
    [[nodiscard]] std::optional<bool> allows_player(std::int32_t protocol) const noexcept {
        if (protocol == 769) return allows(147);
        if (protocol == 772) return allows(149);
        return {};
    }
};

struct Equippable {
    EquipSlot slot{};
    EquipSoundHolder equip_sound;
    std::string_view asset_id;
    std::string_view camera_overlay;
    EquipEntitySet allowed_entities;
    bool dispensable{};
    bool swappable{};
    bool damage_on_hurt{};
    // Only protocol 772 carries these fields.
    bool equip_on_interact{};
    bool can_be_sheared{};
    EquipSoundHolder shearing_sound;
};

// Presence is independent of validity. An invalid override must never
// reactivate the item's default component.
[[nodiscard]] bool has_equippable(const ComponentPatch& patch) noexcept;
[[nodiscard]] bool removes_equippable(const ComponentPatch& patch) noexcept;
[[nodiscard]] std::optional<Equippable> equippable(const ComponentPatch& patch) noexcept;
[[nodiscard]] std::optional<Equippable> equippable_value(std::int32_t protocol, std::span<const std::byte> value) noexcept;

} // namespace circuit::contracts
