// SPDX-License-Identifier: AGPL-3.0-only
#include "natural_gear.hpp"
#include "internal.hpp"
#include "regional_difficulty.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
// Feet, legs, chest and head of each material, from the most common.
constexpr std::array<std::array<std::uint16_t, 4>, 5> materials{{
    {items::leather_boots, items::leather_leggings, items::leather_chestplate, items::leather_helmet},
    {items::golden_boots, items::golden_leggings, items::golden_chestplate, items::golden_helmet},
    {items::chainmail_boots, items::chainmail_leggings, items::chainmail_chestplate, items::chainmail_helmet},
    {items::iron_boots, items::iron_leggings, items::iron_chestplate, items::iron_helmet},
    {items::diamond_boots, items::diamond_leggings, items::diamond_chestplate, items::diamond_helmet},
}};

// Keener eyes where the difficulty is high enough, and now and then a leader,
// who can have up to five times the health, calls help more often and breaks doors.
void lead_zombies(Entity& body, RewardRandom& random, float special) {
    using enum contracts::AttributeKey;
    using enum contracts::AttributeOperation;
    auto own = body.saved_attributes();
    const auto add = [&](contracts::AttributeKey key, const char* id, double amount, contracts::AttributeOperation how) {
        auto next = own.with_modifier(key, {id, amount, how});
        if (!next) throw std::logic_error("cannot keep a birth bonus");
        own = std::move(*next);
    };
    if (const double keen = random.level.next_double() * 1.5 * special; keen > 1.)
        add(follow_range, "minecraft:zombie_random_spawn_bonus", keen, add_multiplied_total);
    if (random.next_float() < .05f * special) {
        add(spawn_reinforcements, "minecraft:leader_zombie_bonus", random.level.next_double() * .25 + .5, add_value);
        add(max_health, "minecraft:leader_zombie_bonus", random.level.next_double() * 3. + 1., add_multiplied_total);
        body.zombie().can_break_doors = true;
    }
    if (!own.empty() && !body.set_saved_attributes(std::move(own))) throw std::logic_error("invalid birth bonus");
}
} // namespace

float special_difficulty(RuleContext& ctx, contracts::Vec3 at) {
    const auto raw = regional_difficulty(ctx.difficulty(), ctx.sky().day_time,
                                         ctx.inhabited_time(contracts::chunk_of(contracts::block_of(at))));
    return std::clamp((raw - 2.f) * .5f, 0.f, 1.f);
}

namespace {
bool enchants(const GameData* data) { return data && !data->table_enchantments.empty() && data->with_enchantments; }
} // namespace

void enchant_born(RuleContext& ctx, LevelRandom& level, std::span<contracts::ItemStack> gear, float special) {
    const auto* data = ctx.data();
    if (special <= 0.f || !enchants(data)) return;
    RewardRandom random{level};
    for (std::size_t slot = 0; slot < std::min<std::size_t>(gear.size(), 6); ++slot) {
        auto& item = gear[slot];
        if (slot == 1 || item.empty() || random.next_float() >= (slot ? .5f : .25f) * special) continue;
        const int cost = 5 + static_cast<int>(special * static_cast<float>(random.next_int(18)));
        if (!enchant_reward(*data, random, item, cost, data->table_enchantments))
            throw std::logic_error("cannot enchant natural gear");
    }
    level = random.level;
}

void enchant_born(RuleContext& ctx, LevelRandom& level, std::span<contracts::ItemStack> gear, contracts::Vec3 at) {
    if (enchants(ctx.data())) enchant_born(ctx, level, gear, special_difficulty(ctx, at));
}

void bless_spider(RuleContext& ctx, Entity& body) {
    if (body.kind != EntityKind::spider || ctx.difficulty() != 3) return;
    auto random = own_random(body);
    if (random.next_float() < .1f * special_difficulty(ctx, body.position)) {
        constexpr std::array<std::uint8_t, 5> gifts{0, 0, 4, 9, 13}; // speed twice, strength, regeneration, invisibility
        if (!body.set_splash_effects({{gifts[static_cast<std::size_t>(random.next_int(5))], {{0, effects::infinite}}}}))
            throw std::logic_error("invalid spider effect");
    }
    keep_random(body, random);
}

// minecraft.wiki "Regional difficulty" and "Zombie"; the counts of both
// official servers are in tests/fixtures/probes/creatures/births.
void dress_undead(RuleContext& ctx, Entity& body) {
    // Drowned, zombified piglins and wither skeletons get no armor, but all the rest.
    const bool armored = body.kind != EntityKind::drowned && body.kind != EntityKind::zombified_piglin &&
                         body.kind != EntityKind::wither_skeleton;
    const bool zombie = !body.skeleton_family();
    const auto special = special_difficulty(ctx, body.position);
    RewardRandom random{own_random(body)};
    auto& u = body.undead();
    auto profile = u.loadout.get();
    if (armored && random.next_float() < .15f * special) {
        auto material = random.next_int(2);
        for (int i = 0; i < 3; ++i) material += random.next_float() < .095f;
        // From the head down. Each further piece can end the set.
        const float stop = ctx.difficulty() == 3 ? .1f : .25f;
        for (int part = 3; part >= 0; --part) {
            if (part < 3 && random.next_float() < stop) break;
            const auto slot = static_cast<std::size_t>(part) + 2;
            profile.equipment[slot] = {materials[static_cast<std::size_t>(material)][static_cast<std::size_t>(part)], 1};
            if (ctx.bundle().protocol == 772) profile.drop_chances[slot] = .085f;
        }
    }
    enchant_born(ctx, random.level, profile.equipment, special);
    u.can_pick_up_loot = random.next_float() < .55f * special;
    if (zombie) body.zombie().can_break_doors = random.next_float() < .1f * special;
    if (!u.loadout.set(std::move(profile))) throw std::logic_error("invalid natural gear");
    if (zombie) lead_zombies(body, random, special);
    keep_random(body, random.level);
}

} // namespace circuit::gameplay::detail
