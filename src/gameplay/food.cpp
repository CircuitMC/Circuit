// SPDX-License-Identifier: AGPL-3.0-only
// The items players eat and drink (client/eat).
#include "food.hpp"
#include "splash.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>

namespace circuit::gameplay::food {
namespace {
using enum Sound;
using enum Special;

// The effects of the foods that give some (minecraft.wiki, each food's
// page), in the order both official servers give them (client/eat: an
// enchanted golden apple's regeneration, resistance, fire resistance and
// absorption; a pufferfish's poison, hunger and nausea).
constexpr std::array<Chance, 2> golden_apple{{{"regeneration", 1, 100, 1.0f}, {"absorption", 0, 2400, 1.0f}}};
constexpr std::array<Chance, 4> enchanted_golden_apple{
    {{"regeneration", 1, 400, 1.0f}, {"resistance", 0, 6000, 1.0f}, {"fire_resistance", 0, 6000, 1.0f}, {"absorption", 3, 2400, 1.0f}}};
constexpr std::array<Chance, 3> pufferfish{{{"poison", 1, 1200, 1.0f}, {"hunger", 2, 300, 1.0f}, {"nausea", 0, 300, 1.0f}}};
constexpr std::array<Chance, 1> rotten_flesh{{{"hunger", 0, 600, 0.8f}}};
constexpr std::array<Chance, 1> chicken{{{"hunger", 0, 600, 0.3f}}};
constexpr std::array<Chance, 1> spider_eye{{{"poison", 0, 100, 1.0f}}};
constexpr std::array<Chance, 1> poisonous_potato{{{"poison", 0, 100, 0.6f}}};

constexpr Consumable make(std::string_view item, std::int32_t nutrition, float modifier, bool always = false, std::int32_t ticks = 32,
                          Sound sound = eat, std::string_view remainder = "", std::span<const Chance> effects = {}, Special special = none) {
    return Consumable{item, nutrition, modifier, always, ticks, sound, remainder, effects, special};
}
// Nutrition and saturation modifiers (minecraft-data foods.json: half its
// saturationRatio over twice the nutrition), whether eaten with full
// hunger, the use's ticks (dried kelp 16, honey 40; the others 32), the
// sound, the remainder, the effects and what else consuming does.
const std::array<Consumable, 43> table{
    make("apple", 4, 0.3f),
    make("baked_potato", 5, 0.6f),
    make("beef", 3, 0.3f),
    make("beetroot", 1, 0.6f),
    make("beetroot_soup", 6, 0.6f, false, 32, eat, "bowl"),
    make("bread", 5, 0.6f),
    make("carrot", 3, 0.6f),
    make("chicken", 2, 0.3f, false, 32, eat, "", chicken),
    make("chorus_fruit", 4, 0.3f, true, 32, eat, "", {}, teleport),
    make("cod", 2, 0.1f),
    make("cooked_beef", 8, 0.8f),
    make("cooked_chicken", 6, 0.6f),
    make("cooked_cod", 5, 0.6f),
    make("cooked_mutton", 6, 0.8f),
    make("cooked_porkchop", 8, 0.8f),
    make("cooked_rabbit", 5, 0.6f),
    make("cooked_salmon", 6, 0.8f),
    make("cookie", 2, 0.1f),
    make("dried_kelp", 1, 0.3f, false, 16),
    make("enchanted_golden_apple", 4, 1.2f, true, 32, eat, "", enchanted_golden_apple),
    make("glow_berries", 2, 0.1f),
    make("golden_apple", 4, 1.2f, true, 32, eat, "", golden_apple),
    make("golden_carrot", 6, 1.2f),
    make("honey_bottle", 6, 0.1f, true, 40, honey_drink, "glass_bottle", {}, remove_poison),
    make("melon_slice", 2, 0.3f),
    make("mushroom_stew", 6, 0.6f, false, 32, eat, "bowl"),
    make("mutton", 2, 0.3f),
    make("poisonous_potato", 2, 0.3f, false, 32, eat, "", poisonous_potato),
    make("porkchop", 3, 0.3f),
    make("potato", 1, 0.3f),
    make("pufferfish", 1, 0.1f, false, 32, eat, "", pufferfish),
    make("pumpkin_pie", 8, 0.3f),
    make("rabbit", 3, 0.3f),
    make("rabbit_stew", 10, 0.6f, false, 32, eat, "bowl"),
    make("rotten_flesh", 4, 0.1f, false, 32, eat, "", rotten_flesh),
    make("salmon", 2, 0.1f),
    make("spider_eye", 2, 0.8f, false, 32, eat, "", spider_eye),
    make("suspicious_stew", 6, 0.6f, true, 32, eat, "bowl", {}, stew),
    make("sweet_berries", 2, 0.1f),
    make("tropical_fish", 1, 0.1f),
    // What is drunk but is no food: always, and without sounds at the end.
    make("milk_bucket", 0, 0.0f, true, 32, drink, "bucket", {}, clear_effects),
    make("potion", 0, 0.0f, true, 32, drink, "glass_bottle", {}, potion),
    make("ominous_bottle", 0, 0.0f, true, 32, drink, "", {}, ominous),
};

const std::unordered_map<std::uint16_t, const Consumable*>& by_item() {
    static const auto map = [] {
        std::unordered_map<std::uint16_t, const Consumable*> m;
        for (const auto& c : table)
            if (const auto id = items::by_name("minecraft:" + std::string(c.item))) m.emplace(*id, &c);
        return m;
    }();
    return map;
}
} // namespace

const Consumable* of(std::uint16_t item) {
    const auto& map = by_item();
    const auto it = map.find(item);
    return it == map.end() ? nullptr : it->second;
}

bool modified(const contracts::ItemStack& stack) {
    const auto& patch = stack.components;
    if (modified(patch)) return true;
    if (patch.empty() || (patch.protocol() != 769 && patch.protocol() != 772)) return false;
    const auto* base = of(stack.item);
    if (!base) return false;
    // Keep a plain potion, stew or ominous bottle on the existing
    // component path. An effect on a different food needs the new one.
    const bool modern = patch.protocol() == 772;
    const auto potion = modern ? 42 : 41;
    const auto stew = modern ? 44 : 42;
    const auto omen = modern ? 54 : 51;
    for (const auto& field : patch.added()) {
        if ((field.type == potion && base->special != Special::potion) ||
            (field.type == stew && base->special != Special::stew) ||
            (field.type == omen && base->special != Special::ominous) ||
            (modern && field.type == 43)) return true;
    }
    for (const auto type : patch.removed()) {
        if ((type == potion && base->special == Special::potion) ||
            (type == stew && base->special == Special::stew) ||
            (type == omen && base->special == Special::ominous)) return true;
    }
    return false;
}

std::optional<std::uint16_t> remainder(std::uint16_t item) {
    const auto* c = of(item);
    if (!c || c->remainder.empty()) return std::nullopt;
    return items::by_name("minecraft:" + std::string(c->remainder));
}

void instant(RuleContext& ctx, PlayerInventory& inventory, std::uint8_t id, std::int32_t amplifier) {
    auto& avatar = *inventory.avatar;
    if (id == 22) {
        const auto points = std::min(amplifier + 1, 20);
        avatar.food = std::min(20, avatar.food + points);
        avatar.saturation = std::min(static_cast<float>(avatar.food), avatar.saturation + 2.f * points);
    } else {
        const auto amount = detail::splash_amount(id, amplifier, 1.0);
        if (id == 5) living::heal(avatar.living, amount);
        else if (id == 6) (void)player::hurt(ctx, inventory, avatar, Harm::magic, amount);
    }
}

void apply(RuleContext& ctx, PlayerAvatar& p, const Use& meal) {
    if (meal.special == Special::clear_effects) living::clear(p.living);
    if (meal.special == Special::remove_poison) living::clear(p.living, effects::id("poison"));
    for (const auto& e : meal.effects) {
        if (e.probability < 1 && ctx.random_float() >= e.probability) continue;
        if (const auto id = effects::id(e.effect)) living::give(p.living, *id, {e.amplifier, e.duration});
    }
    if (meal.food) {
        p.food += std::min(meal.nutrition, 20 - p.food);
        p.saturation = std::min(p.saturation + meal.saturation, static_cast<float>(p.food));
    }
    for (const auto& action : meal.actions) apply_action(ctx, p, action);
    living::finish_tick(p.living);
}

bool apply_action(RuleContext& ctx, PlayerAvatar& p, const Action& action) {
    if (const auto* group = std::get_if<ApplyEffects>(&action)) {
        if (group->probability < 1 && ctx.random_float() >= group->probability) return false;
        for (const auto& [id, level] : group->effects) living::give(p.living, id, level);
    } else if (const auto* group = std::get_if<RemoveEffects>(&action)) {
        for (auto id : group->effects) living::clear(p.living, id);
    } else if (std::holds_alternative<ClearEffects>(action)) {
        living::clear(p.living);
    }
    return true;
}

bool use_sound(std::int32_t ticks, std::int32_t left) noexcept {
    if (left == 0) return true;
    const auto before = left + 1;
    return left > 0 && before % 4 == 0 && ticks - before > ticks / 5;
}

std::vector<Action> totem() {
    ApplyEffects granted;
    granted.effects.emplace_back(effects::id("regeneration").value(), effects::Level{1, 900});
    granted.effects.emplace_back(effects::id("absorption").value(), effects::Level{1, 100});
    granted.effects.emplace_back(effects::id("fire_resistance").value(), effects::Level{0, 800});
    std::vector<Action> result;
    result.emplace_back(ClearEffects{});
    result.emplace_back(std::move(granted));
    return result;
}

} // namespace circuit::gameplay::food
