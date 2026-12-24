// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/item_ids.hpp>
#include <cstdint>
#include <optional>
#include <string_view>

namespace circuit::gameplay {

constexpr bool egg_item(std::uint16_t item) noexcept {
    return item == items::egg || item == items::blue_egg || item == items::brown_egg;
}

constexpr bool throwable_egg(std::uint16_t item, int protocol) noexcept {
    return item == items::egg || (protocol == 772 && egg_item(item));
}

// A thrown entity's registry name and the default item in its Item tag
// are separate. Only the former changed for splash potions.
struct SummonedThrow {
    std::string_view type;
    std::uint16_t item;

    [[nodiscard]] constexpr bool wind() const noexcept {
        return type == "minecraft:wind_charge" || type == "minecraft:breeze_wind_charge";
    }

    [[nodiscard]] constexpr bool directional() const noexcept {
        return wind() || type == "minecraft:wither_skull" || type == "minecraft:shulker_bullet" ||
               type == "minecraft:llama_spit" || type == "minecraft:dragon_fireball" || type == "minecraft:small_fireball" || type == "minecraft:fireball";
    }

    [[nodiscard]] constexpr bool flight() const noexcept {
        return item == items::arrow || item == items::spectral_arrow || item == items::trident || item == items::firework_rocket;
    }

    [[nodiscard]] constexpr bool accepts(std::uint16_t id, int protocol) const noexcept {
        if (item == items::splash_potion || item == items::lingering_potion)
            return id == items::splash_potion || id == items::lingering_potion;
        if (directional()) return item ? id != 0 : id == 0;
        if (item == items::arrow) return id == items::arrow || id == items::tipped_arrow;
        return item == items::egg ? throwable_egg(id, protocol) : item == id;
    }
};
[[nodiscard]] constexpr std::optional<SummonedThrow> summoned_throw(std::string_view name, int protocol) noexcept {
    if (protocol != 769 && protocol != 772) return {};
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "llama_spit") return SummonedThrow{"minecraft:llama_spit", 0};
    if (name == "wither_skull") return SummonedThrow{"minecraft:wither_skull", 0};
    if (name == "shulker_bullet") return SummonedThrow{"minecraft:shulker_bullet", 0};
    if (name == "wind_charge") return SummonedThrow{"minecraft:wind_charge", 0};
    if (name == "breeze_wind_charge") return SummonedThrow{"minecraft:breeze_wind_charge", 0};
    if (name == "dragon_fireball") return SummonedThrow{"minecraft:dragon_fireball", 0};
    if (name == "small_fireball") return SummonedThrow{"minecraft:small_fireball", items::fire_charge};
    if (name == "fireball") return SummonedThrow{"minecraft:fireball", items::fire_charge};
    if (name == "arrow") return SummonedThrow{"minecraft:arrow", items::arrow};
    if (name == "spectral_arrow") return SummonedThrow{"minecraft:spectral_arrow", items::spectral_arrow};
    if (name == "trident") return SummonedThrow{"minecraft:trident", items::trident};
    if (name == "firework_rocket") return SummonedThrow{"minecraft:firework_rocket", items::firework_rocket};
    if (name == "snowball") return SummonedThrow{"minecraft:snowball", items::snowball};
    if (name == "egg") return SummonedThrow{"minecraft:egg", items::egg};
    if (name == "ender_pearl") return SummonedThrow{"minecraft:ender_pearl", items::ender_pearl};
    if (name == "experience_bottle") return SummonedThrow{"minecraft:experience_bottle", items::experience_bottle};
    if (protocol == 769 && name == "potion") return SummonedThrow{"minecraft:potion", items::splash_potion};
    if (protocol == 772 && name == "lingering_potion")
        return SummonedThrow{"minecraft:lingering_potion", items::lingering_potion};
    if (protocol == 772 && name == "splash_potion") return SummonedThrow{"minecraft:splash_potion", items::splash_potion};
    return {};
}

} // namespace circuit::gameplay
