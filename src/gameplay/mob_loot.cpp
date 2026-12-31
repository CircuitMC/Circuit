// SPDX-License-Identifier: AGPL-3.0-only
#include "mob_reward.hpp"
#include "item_wear.hpp"
#include "patrol_captain.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <array>

namespace circuit::gameplay::detail::mob_loot {
namespace {
constexpr std::array<std::string_view, 16> dyes{
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
    "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};

std::string table_of(EntityKind kind) {
    std::string id(entity_kind_name(kind));
    id.insert(id.find(':') + 1, "entities/");
    return id;
}

// A young one of these leaves nothing. Young zombies do.
bool too_young(const Entity& body) {
    if (body.kind == EntityKind::cat) return body.mob().cat().profile.age < 0;
    if (equipped_kind(body.kind)) {
        const bool grows = wild_kind(body.kind) || equine(body.kind) || body.kind == EntityKind::hoglin ||
                           body.kind == EntityKind::strider || body.kind == EntityKind::camel ||
                           body.kind == EntityKind::happy_ghast;
        return grows && body.mob().equipped().profile.young();
    }
    return animal_species(body.kind) && body.animal().timers.age < 0;
}

RewardEntity subject(const Entity& body, const GameData* data, std::string_view holder) {
    RewardEntity e{.type = entity_kind_name(body.kind), .holder = holder};
    if (body.undead_family()) {
        e.burning = body.undead().activity.arrow_fire > 0;
        e.baby = body.zombie_family() && body.zombie().baby;
    } else if (body.fish_family()) {
        e.burning = body.fish().fire > 0;
    } else if (body.has_ground_body()) {
        e.burning = body.hostile_mob().activity.arrow_fire > 0;
        if (body.slime_family()) e.size = body.mob().slime.size;
        if (equipped_kind(body.kind)) e.baby = body.mob().equipped().profile.young();
        if (body.kind == EntityKind::mooshroom)
            e.variant = contracts::wildlife::as<contracts::wildlife::Mooshroom>(body.mob().equipped().profile).brown ? "brown" : "red";
        e.captain = drops_omen(body, data);
    } else {
        e.burning = body.animal().timers.arrow_fire > 0;
        if (body.kind == EntityKind::sheep) {
            e.sheared = body.animal().sheared;
            e.color = dyes.at(body.animal().wool_color);
        }
        if (body.kind == EntityKind::chicken) {
            const auto variant = body.animal().variant;
            e.variant = variant == ChickenVariant::cold ? "cold" : variant == ChickenVariant::warm ? "warm" : "temperate";
        }
    }
    return e;
}
} // namespace

bool uses_table(const RuleContext& ctx, EntityKind kind) {
    const auto* data = ctx.data();
    if (!data || (data->reward_tables.empty() && data->replaced_mob_tables.empty())) return false;
    const auto id = table_of(kind);
    return data->reward_tables.contains(id) || data->replaced_mob_tables.contains(id);
}

Rolled roll(RuleContext& ctx, const Entity& body, const Kill& kill, Cursors* cursors, LevelRandom& local) {
    Rolled out;
    const auto& data = *ctx.data();
    const auto found = data.reward_tables.find(table_of(body.kind));
    if (too_young(body) || found == data.reward_tables.end() || !found->second) return out;
    const auto& table = *found->second;
    RewardRandom random{local};
    if (!table.sequence().empty()) {
        if (cursors && cursors->contains(table.sequence())) random.named = cursors->at(table.sequence());
        else random.named = ctx.preview_random_sequence(table.sequence(), table.sequence_hash());
        if (!random.named) return out;
    }
    const auto holder = body.uuid.text();
    const auto sky = ctx.sky();
    const auto pos = contracts::block_of(body.position);
    RewardContext context;
    context.subject = subject(body, &data, holder);
    if (kill.weapon) context.attacker = {.type = "minecraft:player", .smelts_loot = kill.smelts};
    else if (kill.archer) context.attacker = {.type = "minecraft:skeleton"};
    if (kill.direct) {
        context.direct = context.attacker;
        context.damage = "minecraft:player_attack";
    } else if (kill.returned_fireball) {
        context.direct.type = "minecraft:fireball";
        context.damage = "minecraft:fireball";
    } else if (kill.archer) {
        context.direct.type = "minecraft:arrow";
        context.damage = "minecraft:arrow";
    }
    context.killed_by_player = kill.credited;
    context.looting = kill.looting;
    context.day_time = sky.day_time;
    context.raining = sky.raining;
    context.thundering = sky.thundering;
    context.biome = ctx.biome_at(pos);
    context.dimension = ctx.dimension();
    context.position = pos;
    context.queries.score = [&ctx](std::string_view who, std::string_view objective) -> std::optional<std::int32_t> {
        const auto* board = ctx.active_scores();
        if (!board) return {};
        const auto entry = board->objectives().find(objective);
        if (entry == board->objectives().end()) return {};
        const auto score = entry->second.scores.find(who);
        return score == entry->second.scores.end() ? std::nullopt : std::optional{score->second};
    };
    auto stacks = table.roll(data, random, context);
    if (!stacks || stacks->size() > 1024) return out;
    std::erase_if(*stacks, [](const auto& stack) { return stack.empty(); });
    if (std::ranges::any_of(*stacks, [&](const auto& stack) { return !item_wear::fits(stack, ctx.bundle().protocol); }))
        return out;
    out.stacks = std::move(*stacks);
    if (random.named) {
        out.key = table.sequence();
        out.hash = table.sequence_hash();
        out.next = *random.named;
        if (cursors) cursors->insert_or_assign(out.key, out.next);
    } else local = random.level;
    return out;
}

void commit(RuleContext& ctx, const Rolled& rolled) {
    if (!rolled.key.empty()) ctx.random_sequence(rolled.key, rolled.hash) = rolled.next;
}

const RewardTable* reward_table(const RuleContext& ctx, std::string_view name) {
    const auto* data = ctx.data();
    if (!data) return nullptr;
    const auto it = data->reward_tables.find(name);
    return it != data->reward_tables.end() ? it->second.get() : nullptr;
}

std::optional<Reward> reward(RuleContext& ctx, const Entity& body, const RewardTable& table,
                             const contracts::ItemStack* tool) {
    const auto holder = body.uuid.text();
    const auto sky = ctx.sky();
    RewardContext env;
    env.subject = subject(body, ctx.data(), holder);
    env.tool = tool;
    env.position = contracts::block_of(body.position);
    env.biome = ctx.biome_at(*env.position);
    env.dimension = ctx.dimension();
    env.day_time = sky.day_time;
    env.raining = sky.raining;
    env.thundering = sky.thundering;
    RewardRandom random;
    if (!table.sequence().empty()) {
        random.named = ctx.preview_random_sequence(table.sequence(), table.sequence_hash());
        if (!random.named) return {};
    } else random.level = ctx.preview_level_random();
    auto stacks = table.roll(*ctx.data(), random, env);
    if (!stacks) return {};
    Reward out;
    for (auto& stack : *stacks) {
        if (stack.empty()) continue;
        if (!item_wear::fits(stack, ctx.bundle().protocol)) return {};
        // Sheep and mooshrooms release one entity for each unit.
        const bool split = tool && (body.kind == EntityKind::sheep || body.kind == EntityKind::mooshroom);
        const auto n = split ? stack.count : 1;
        if (out.drops.stacks.size() + n > 1024) return {};
        if (split) stack.count = 1;
        out.drops.stacks.insert(out.drops.stacks.end(), n, stack);
    }
    if (random.named) {
        out.drops.key = table.sequence();
        out.drops.hash = table.sequence_hash();
        out.drops.next = *random.named;
    } else if (random.level.draws() != ctx.preview_level_random().draws()) out.level = random.level;
    return out;
}

void Reward::publish(RuleContext& ctx) const {
    commit(ctx, drops);
    if (level) ctx.random_draws([&](LevelRandom& current) { current = *level; return true; });
}

namespace {
int raised(const RuleContext& ctx, EntityKind kind, int points, const contracts::ItemStack* weapon,
           const std::function<float()>& draw) {
    const auto* data = ctx.data();
    if (points <= 0 || !weapon || weapon->empty() || !data || !data->enchantments_of) return points;
    auto value = static_cast<float>(points);
    for (const auto& [id, level] : data->enchantments_of(weapon->components, false)) {
        const auto found = data->enchantment_effects.find(id);
        if (found == data->enchantment_effects.end() || found->second.mob_experience.empty()) continue;
        value = enchantments::mob_experience(found->second, value, {entity_kind_name(kind), level, &draw});
    }
    return static_cast<int>(std::clamp(value, 0.f, 1'000'000.f));
}

} // namespace

int experience(const RuleContext& ctx, EntityKind kind, int points, const contracts::ItemStack* weapon, LevelRandom& local) {
    return raised(ctx, kind, points, weapon, [&local] { return local.next_float(); });
}

unsigned animal_orbs(const RuleContext& ctx, EntityKind kind, const contracts::ItemStack* weapon) {
    int most = 3;
    for (int points = 1; points <= 3; ++points)
        for (const float end : {0.f, 0.99999994f})
            most = std::max(most, raised(ctx, kind, points, weapon, [end] { return end; }));
    // Up to three points are two orbs; above that, orbs of 73 and the rest.
    return most <= 3 ? 2 : static_cast<unsigned>(most / 73 + 8);
}

} // namespace circuit::gameplay::detail::mob_loot
