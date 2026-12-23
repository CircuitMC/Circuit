// SPDX-License-Identifier: AGPL-3.0-only
#include "arrow_effects.hpp"
#include "item_metadata.hpp"
#include <circuit/gameplay/items.hpp>
#include "potion_color.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <bit>

namespace circuit::server {
namespace {

// Most arrows use their effect's particle color. The four potion types
// below have a different particle, so use their observed arrow metadata
// on both target versions. Unknown colors require an explicit override.
std::optional<std::uint32_t> effect_color(std::uint8_t id) {
    const auto particle = gameplay::effects::particle(id);
    if (particle.type == "entity_effect") return particle.color;
    if (particle.type == "small_gust") return 0xffbdc9ffu;
    if (particle.type == "item_cobweb") return 0xff78695au;
    if (particle.type == "item_slime") return 0xff99ffa3u;
    if (particle.type == "infested") return 0xff8c9b8cu;
    return {};
}

} // namespace

std::optional<std::int32_t> mixed_potion_color(const gameplay::GameData::ItemEffects& effects) {
    std::uint64_t red{}, green{}, blue{}, weight{};
    for (const auto& [id, level] : effects) {
        if (!level.particles) continue;
        const auto color = effect_color(id);
        if (!color) return {};
        const auto n = static_cast<std::uint64_t>(level.amplifier + 1);
        weight += n;
        red += n * ((*color >> 16) & 255);
        green += n * ((*color >> 8) & 255);
        blue += n * (*color & 255);
    }
    if (!weight) return std::bit_cast<std::int32_t>(0xff385dc6u);
    const auto rgb = (red / weight << 16) | (green / weight << 8) | (blue / weight);
    return std::bit_cast<std::int32_t>(0xff000000u | static_cast<std::uint32_t>(rgb));
}

std::optional<gameplay::GameData::ArrowEffects> arrow_effects(const protocol::ComponentCodec& codec,
                                                           const contracts::ItemStack& stack) {
    using namespace gameplay;
    if (stack.empty() || stack.count > items::max_stack(stack) || stack.damage ||
        (stack.item != items::arrow && stack.item != items::spectral_arrow && stack.item != items::tipped_arrow)) return {};
    GameData::ArrowEffects result;
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    const auto& patch = parts->rest;
    if (!patch.empty()) {
        if (patch.protocol() != codec.protocol()) return {};
        for (const auto type : patch.removed())
            if (!item_metadata::accepts(codec.type_name(type))) return {};
        for (const auto& part : patch.added()) {
            if (item_metadata::entity_data(codec.type_name(part.type))) return {};
            if (item_metadata::accepts(codec.type_name(part.type))) {
                const auto tag = codec.to_save(part.type, part.value, {});
                if (!tag || item_metadata::encode(codec, part.type, *tag, {}) != part.value) return {};
                continue;
            }
            if (stack.item == items::tipped_arrow && part.type == codec.type_id("potion_contents")) continue;
            if (part.type == codec.type_id("intangible_projectile")) {
                // Both editions send this marker as an empty network NBT
                // compound. It controls recovery, not ammunition consumption.
                if (part.value.size() != 2 || part.value[0] != std::byte{10} || part.value[1] != std::byte{0}) return {};
                result.intangible = true;
                continue;
            }
            if (part.type != codec.type_id("custom_data")) return {};
            const auto checked = codec.canonical_value(part.type, part.value, {});
            if (!checked || *checked != part.value || part.value.empty() || part.value.front() != std::byte{10}) return {};
        }
    }
    if (stack.item == items::spectral_arrow)
        result.effects.emplace_back(effects::id("glowing").value(), effects::Level{0, 200});
    if (stack.item != items::tipped_arrow) return result;

    const auto contents = codec.potion_contents_of(patch);
    if (!contents) return {};
    if (contents->potion) {
        if (*contents->potion >= potions::names().size()) return {};
        for (const auto& e : potions::effects(*contents->potion)) {
            const auto id = effects::id(e.effect);
            if (!id) return {};
            result.effects.emplace_back(*id, effects::Level{e.amplifier, std::max(1, e.duration / 8)});
        }
    }
    for (const auto& e : contents->effects) {
        if (e.effect < 0 || e.effect >= static_cast<int>(effects::count)) return {};
        // The same 96-tick custom effect hits for 96 ticks on 769 and
        // 12 on 772. Preset effects above are shortened on both versions.
        const auto duration = codec.protocol() == 769 ? e.duration : std::max(1, e.duration / 8);
        result.effects.emplace_back(static_cast<std::uint8_t>(e.effect),
                                    effects::Level{e.amplifier, duration, e.ambient, e.particles, e.icon});
    }
    result.color = contents->color;
    if (!result.color && (contents->potion || !result.effects.empty())) {
        result.color = mixed_potion_color(result.effects);
        if (!result.color) return {};
    }
    return result;
}

} // namespace circuit::server
