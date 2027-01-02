// SPDX-License-Identifier: AGPL-3.0-only
#include "arrow_effects.hpp"
#include "item_metadata.hpp"
#include "potion_components.hpp"
#include <circuit/gameplay/items.hpp>
#include "potion_color.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>

namespace circuit::server {
namespace {

struct SkeletonEffect {
    std::string_view id;
    std::int32_t duration;
    contracts::ItemStack gameplay::GameData::* slot;
    contracts::ItemStack gameplay::GameData::* drop;
};

constexpr std::array skeleton_effects{
    SkeletonEffect{"minecraft:slowness", 600, &gameplay::GameData::stray_arrow, &gameplay::GameData::stray_drop},
    SkeletonEffect{"minecraft:poison", 100, &gameplay::GameData::bogged_arrow, &gameplay::GameData::bogged_drop},
};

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

bool load_skeleton_arrows(const protocol::ComponentCodec& codec, gameplay::GameData& game) {
    using namespace protocol::nbt;
    const auto type = codec.type_id("potion_contents");
    if (!type) return false;
    for (const auto& source : skeleton_effects) {
        auto level = Tag::compound();
        level.set("id", Tag::string(std::string(source.id)));
        level.set("duration", Tag::int_(source.duration));
        level.set("show_icon", Tag::boolean(true));
        auto list = Tag::list(TagType::compound);
        list.push(std::move(level));
        auto contents = Tag::compound();
        contents.set("custom_effects", std::move(list));
        auto value = potion_from_tag(contents, PotionForm::saved);
        if (!value) return false;
        auto patch = contracts::ComponentPatch::make(codec.protocol(), {{*type, std::move(*value)}}, {}, {});
        const auto parsed = codec.potion_contents_of(patch);
        const auto id = gameplay::effects::id(source.id);
        if (!parsed || !id || parsed->effects.size() != 1 ||
            parsed->effects.front() != protocol::ComponentCodec::ItemEffect{*id, 0, source.duration}) return false;
        const auto potion = gameplay::potions::id(source.id);
        if (!potion) return false;
        auto drop = codec.with_potion({}, *potion, {});
        if (!drop) return false;
        game.*source.slot = {gameplay::items::arrow, 1, 0, std::move(patch)};
        game.*source.drop = {gameplay::items::tipped_arrow, 1, 0, std::move(*drop)};
    }
    return true;
}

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
    if (stack.empty() || stack.count > items::max_stack(stack) || !items::valid_damage(stack) ||
        (stack.item != items::arrow && stack.item != items::spectral_arrow && stack.item != items::tipped_arrow)) return {};
    GameData::ArrowEffects result;
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    const auto& patch = parts->rest;
    bool regular_contents = false;
    // In 1.21.4 presets are shortened on either item, while custom
    // durations survive intact. In 1.21.8 the scale of the item shortens
    // both sources, and an ordinary arrow retains both durations.
    const bool legacy = codec.protocol() == 769;
    float scale = legacy || stack.item == items::tipped_arrow ? .125f : 1.f;
    const auto scaled = [&](std::int32_t ticks) {
        const auto value = static_cast<float>(ticks) * scale;
        return value >= 0x1p31f ? std::numeric_limits<std::int32_t>::max() : std::max(1, static_cast<std::int32_t>(value));
    };
    if (!patch.empty()) {
        if (patch.protocol() != codec.protocol()) return {};
        // New command fields do not automatically become inert arrow
        // metadata.
        const auto metadata = [](std::string_view key) {
            return key != "ominous_bottle_amplifier" && item_metadata::accepts(key);
        };
        for (const auto type : patch.removed())
            if (!metadata(codec.type_name(type))) return {};
        for (const auto& part : patch.added()) {
            if (item_metadata::entity_data(codec.type_name(part.type))) return {};
            if (metadata(codec.type_name(part.type))) {
                const auto tag = codec.to_save(part.type, part.value, {});
                if (!tag || item_metadata::encode(codec, part.type, *tag, {}) != part.value) return {};
                continue;
            }
            if (part.type == codec.type_id("potion_contents")) {
                regular_contents = stack.item == items::arrow;
                continue;
            }
            if (part.type == codec.type_id("potion_duration_scale")) {
                protocol::Reader reader(part.value);
                const auto value = reader.f32();
                if (!value || reader.remaining() || !std::isfinite(*value) || *value < 0) return {};
                scale = *value;
                continue;
            }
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
    if (stack.item != items::tipped_arrow && !regular_contents) return result;

    const auto contents = codec.potion_contents_of(patch);
    if (!contents) return {};
    if (contents->potion) {
        if (*contents->potion >= potions::names().size()) return {};
        for (const auto& e : potions::effects(*contents->potion)) {
            const auto id = effects::id(e.effect);
            if (!id) return {};
            const auto duration = scaled(e.duration);
            result.effects.emplace_back(*id, effects::Level{e.amplifier, duration});
        }
    }
    for (const auto& e : contents->effects) {
        if (e.effect < 0 || e.effect >= static_cast<int>(effects::count)) return {};
        // An effect that is already over is not given. One without an end
        // keeps it.
        const bool over = !e.duration || e.duration < effects::infinite;
        if (over && !effects::instant(static_cast<std::uint8_t>(e.effect))) continue;
        const auto duration = over ? 1 : legacy || e.duration == effects::infinite ? e.duration : scaled(e.duration);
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
