// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "gifts.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "criteria.hpp"
#include "internal.hpp"
#include "mob_reward.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::gifts {
using namespace contracts;
namespace {
// data/minecraft/loot_table/gameplay/piglin_bartering.json. The order
// matters even for entries shared by both releases.
struct Reward {
    std::uint16_t item, weight;
    std::uint8_t lo{1}, hi{1};
    std::string_view potion{};
};
constexpr Reward pool[]{
    {items::enchanted_book, 5}, {items::iron_boots, 8},
    {items::potion, 8, 1, 1, "minecraft:fire_resistance"},
    {items::splash_potion, 8, 1, 1, "minecraft:fire_resistance"},
    {items::potion, 10, 1, 1, "minecraft:water"},
    {items::iron_nugget, 10, 10, 36}, {items::ender_pearl, 10, 2, 4}, {items::dried_ghast, 10},
    {items::string, 20, 3, 9}, {items::quartz, 20, 5, 12}, {items::obsidian, 40},
    {items::crying_obsidian, 40, 1, 3}, {items::fire_charge, 40}, {items::leather, 40, 2, 4},
    {items::soul_sand, 40, 2, 8}, {items::nether_brick, 40, 2, 8}, {items::spectral_arrow, 40, 6, 12},
    {items::gravel, 40, 8, 16}, {items::blackstone, 40, 8, 16},
};
constexpr int total(bool modern) {
    int weight = 0;
    for (auto r : pool) if (modern || r.item != items::dried_ghast) weight += r.weight;
    return weight;
}
static_assert(total(false) == 459 && total(true) == 469);

std::optional<ItemStack> roll(RuleContext& ctx, RandomSequence& random) {
    const bool modern = ctx.bundle().protocol == 772;
    auto draw = random.next_int(total(modern));
    for (const auto& r : pool) {
        if (!modern && r.item == items::dried_ghast) continue;
        if (draw >= r.weight) {
            draw -= r.weight;
            continue;
        }
        ItemStack item{r.item, r.lo};
        if (r.hi > r.lo) item.count += random.next_int(r.hi - r.lo + 1);
        const auto* data = ctx.data();
        if (!r.potion.empty()) {
            if (!data || !data->with_potion) return {};
            auto patch = data->with_potion({}, r.potion);
            if (!patch) return {};
            item.components = std::move(*patch);
        } else if (r.item == items::iron_boots || r.item == items::enchanted_book) {
            if (!data || !data->enchanted) return {};
            // Selection from the single-element options tag precedes level selection.
            (void)random.next_int(1);
            auto ench = data->enchanted({{"minecraft:soul_speed", 1 + random.next_int(3)}});
            if (!ench) return {};
            if (r.item == items::enchanted_book) {
                if (!data->enchantments_of || !data->with_enchantments) return {};
                const auto levels = data->enchantments_of(*ench, false);
                if (levels.size() != 1) return {};
                ench = data->with_enchantments({}, true, levels, false, 0);
                if (!ench) return {};
            }
            item.components = std::move(*ench);
        }
        return item;
    }
    return {};
}

void complete(RuleContext& ctx, Entity& actor) {
    auto& a = actor.mob().edit_equipped();
    auto& p = a.profile;
    auto& off = p.gear[1];
    if (off.empty()) return;
    if (p.young() || off.item != items::gold_ingot) {
        const auto gift = p.young() ? p.gear[0] : off;
        if (!gift.empty() && p.inventory.size() >= 8 && !ctx.can_spawn_linked(1)) {
            a.admire = 1;
            return;
        }
        if (p.young()) {
            p.gear[0] = off;
            p.drop[0] = 2.f;
        }
        off = {};
        if (gift.empty()) return;
        if (p.inventory.size() < 8) p.inventory.push_back(gift);
        else drop(ctx, actor, gift);
        return;
    }
    static const std::string table{"minecraft:gameplay/piglin_bartering"};
    constexpr SequenceIdHash hash{0xf79b444cdb83b923ULL, 0xe09fad0dcb68166aULL};
    mob_loot::Reward reward;
    if (const auto* program = mob_loot::reward_table(ctx, table)) {
        auto preview = mob_loot::reward(ctx, actor, *program);
        if (!preview) {
            a.admire = 1;
            return;
        }
        reward = std::move(*preview);
    } else {
        auto next = ctx.preview_random_sequence(table, hash);
        auto result = next ? roll(ctx, *next) : std::nullopt;
        if (!result) {
            // A missing component adapter must neither consume the ingot
            // nor skip the named stream's reward.
            a.admire = 1;
            return;
        }
        reward.drops = {{std::move(*result)}, table, hash, *next};
    }
    if (!reward.drops.stacks.empty() && !ctx.can_spawn_linked(reward.drops.stacks.size())) {
        a.admire = 1;
        return;
    }
    off = {};
    reward.publish(ctx);
    if (reward.drops.stacks.empty()) return;
    const auto pos = actor.position;
    auto who = ctx.nearest_player(pos, 16.);
    Vec3 aim{};
    if (who) {
        aim = who->position;
        aim.y += 1.;
        nether::sound(ctx, actor, TraceKind::piglin_jealous);
    } else {
        auto r = own_random(actor);
        aim = {pos.x + r.next_int(9) - 4., pos.y + 1, pos.z + r.next_int(9) - 4.};
        keep_random(actor, r);
    }
    const auto x = aim.x - pos.x, y = aim.y - pos.y, z = aim.z - pos.z;
    const auto length = std::hypot(x, y, z);
    const auto speed = length > .0001 ? .3f / length : 0.;
    const auto id = actor.id;
    for (auto& stack : reward.drops.stacks)
        drop(ctx, *ctx.peek_entity(id), std::move(stack), {x * speed, y * speed, z * speed});
}

void collect(RuleContext& ctx, Entity& e, EntityId id) {
    const auto* item = ctx.peek_entity(id);
    const auto pos = block_of(item->position);
    const auto before = item->item().stack;
    auto& state = e.mob().edit_equipped();
    auto& p = state.profile;
    const auto previous = p.gear[1];
    p.gear[1] = before;
    p.gear[1].count = 1;
    p.drop[1] = 2.f;
    state.admire = 120;
    nether::clear(e);
    const auto receiver = e.id;
    ctx.record(TraceKind::mob_collect, pos, id.value, receiver.value, 1);
    criteria::given(ctx, *ctx.peek_entity(id), *ctx.peek_entity(receiver));
    if (before.count == 1) {
        ctx.record(TraceKind::entity_removed, pos, id.value, std::to_underlying(RemovalReason::picked_up));
        ctx.remove_entity(id);
    } else {
        auto& rest = ctx.entity(id)->item().stack;
        --rest.count;
        ctx.record(TraceKind::entity_stack_changed, pos, id.value, pack_stack(before), pack_stack(rest));
    }
    if (!previous.empty()) drop(ctx, *ctx.peek_entity(receiver), previous);
}
} // namespace

bool pay(RuleContext& ctx, EntityId id, std::optional<Vec3>& destination) {
    auto& e = *ctx.entity(id);
    auto& m = e.mob();
    auto& a = m.edit_equipped();
    if (a.admire) {
        if (a.admire == 120) nether::sound(ctx, e, TraceKind::piglin_admire);
        if (--a.admire) return true;
        complete(ctx, e);
    }
    auto& body = *ctx.entity(id);
    const auto& gear = body.mob().equipped();
    if (gear.admire || gear.refuse || gear.flee || !gear.profile.pickup ||
        gear.profile.gear[0].item == items::gold_ingot || !ctx.game_rule("mobGriefing")) return gear.admire != 0;
    const auto area = entity_box(body);
    const auto feet = body.position;
    auto eyes = feet;
    eyes.y += *entity_eye_height(body);
    auto best = 9.;
    for (auto item : entities_intersecting(ctx, area.inflate(9., 4., 9.))) {
        const auto* entity = ctx.peek_entity(item);
        if (!entity || entity->kind != EntityKind::item || entity->item().pickup_delay ||
            entity->item().stack.item != items::gold_ingot) continue;
        if (area.inflate(1., 0., 1.).intersects(entity_box(*entity))) {
            if (!gear.profile.gear[1].empty() && !ctx.can_spawn_linked(1)) return false;
            collect(ctx, body, item);
            destination.reset();
            return true;
        }
        const auto point = entity->position;
        const auto d = std::hypot(point.x - feet.x, point.y - feet.y, point.z - feet.z);
        if (d < best && !first_block(ctx, eyes, point, RayPurpose::item)) {
            best = d;
            destination = point;
        }
    }
    if (destination) nether::clear(body);
    return destination.has_value();
}
} // namespace circuit::gameplay::detail::gifts
