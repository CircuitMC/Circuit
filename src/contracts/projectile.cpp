// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/projectile.hpp>
#include <circuit/contracts/text.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::contracts {

bool valid_projectile_tags(std::span<const std::string> names) noexcept {
    if (names.size() > max_projectile_tags) return false;
    if (names.empty()) return true;
    std::array<std::uint16_t, max_projectile_tags> order;
    std::size_t remaining = max_projectile_tag_bytes;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& name = names[i];
        if (name.size() > remaining || name.size() > max_projectile_tag_string || !utf16_length(name)) return false;
        remaining -= name.size();
        // Modified UTF-8 adds one byte for NUL and two for each
        // supplementary code point encoded as a UTF-16 surrogate pair.
        auto modified = name.size();
        for (unsigned char c : name) modified += c == 0 ? 1 : c >= 0xf0 ? 2 : 0;
        if (modified > max_projectile_tag_string) return false;
        order[i] = static_cast<std::uint16_t>(i);
    }
    // Fixed scratch space, no copies of the strings, O(n log n) comparisons.
    const auto less = [&](std::uint16_t a, std::uint16_t b) noexcept { return names[a] < names[b]; };
    auto end = order.begin() + names.size();
    std::make_heap(order.begin(), end, less);
    std::sort_heap(order.begin(), end, less);
    for (std::size_t i = 1; i < names.size(); ++i)
        if (names[order[i - 1]] == names[order[i]]) return false;
    return true;
}

bool ProjectileSummon::valid(std::string_view type) const noexcept {
    const auto supported = [](const ItemStack& stack) {
        const auto protocol = stack.components.protocol();
        return !stack.empty() && stack.count <= max_stack_size &&
               (stack.components.empty() || protocol == 769 || protocol == 772);
    };
    if (lingering) {
        if (flight || directional || (type != "minecraft:potion" && type != "minecraft:splash_potion" &&
                                       type != "minecraft:lingering_potion")) return false;
    } else if (type == "minecraft:lingering_potion") return false;
    if (directional) {
        const auto& d = *directional;
        if (flight || !(std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f &&
                        std::abs(d.acceleration) <= 3.) || !valid_projectile_tags(tags)) return false;
        if (type == "minecraft:shulker_bullet")
            return d.guidance.valid() && !d.power && !d.acceleration && item == ItemStack{};
        if (d.guidance != BulletGuidance{}) return false;
        if (type == "minecraft:wither_skull") return d.power <= 1 && item == ItemStack{};
        if (type == "minecraft:llama_spit") return !d.power && !d.acceleration && item == ItemStack{};
        if (type == "minecraft:dragon_fireball" || type == "minecraft:wind_charge" ||
            type == "minecraft:breeze_wind_charge") return !d.power && item == ItemStack{};
        return (type == "minecraft:fireball" ? d.power <= 8 :
                type == "minecraft:small_fireball" && !d.power) && supported(item) && item.count == 1;
    }
    if (!supported(item) || !(std::abs(yaw) <= 360.f && std::abs(pitch) <= 90.f) || !valid_projectile_tags(tags))
        return false;
    if (flight) {
        const auto& f = *flight;
        if (f.fire < -1 || f.life < 0 || f.pickup > 2 || f.shake > 7) return false;
        if (type == "minecraft:firework_rocket") {
            return !item.damage && f.life <= 2571 && f.lifetime >= 0 && f.lifetime <= 2571 &&
                   !f.critical && !f.in_ground && !f.dealt_damage && !f.pickup && !f.shake && f.duration == 200 &&
                   f.damage == 2.0 && f.weapon == ItemStack{};
        }
        if (f.life > 32767 || (f.life && !f.in_ground) || f.angled || f.lifetime) return false;
        if (type == "minecraft:trident")
            return !f.critical && f.duration == 200 && f.damage == 2.0 && f.weapon == ItemStack{};
        if (type != "minecraft:arrow" && type != "minecraft:spectral_arrow") return false;
        if (f.dealt_damage || f.duration < -1 || (type == "minecraft:arrow" && f.duration != 200) ||
            !(f.damage >= 0.0 && f.damage <= 1024.0) || std::signbit(f.damage)) return false;
        return f.weapon == ItemStack{} || (supported(f.weapon) && (f.weapon.components.empty() ||
               item.components.empty() || item.components.protocol() == f.weapon.components.protocol()));
    }
    if (type != "minecraft:snowball" && type != "minecraft:egg" &&
        type != "minecraft:experience_bottle" && type != "minecraft:ender_pearl" &&
        type != "minecraft:potion" && type != "minecraft:splash_potion" && type != "minecraft:lingering_potion") return false;
    return item.count == 1 && !item.damage;
}

} // namespace circuit::contracts
