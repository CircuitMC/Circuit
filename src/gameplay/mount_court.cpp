// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "woodland.hpp"
#include "mount.hpp"
#include "cow_breeding.hpp"
#include "wild_care.hpp"
#include "equipped_life.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;
namespace {
double apart(Vec3 a, Vec3 b) {
    const auto square = [](double d) { return d*d; };
    return square(a.x - b.x) + square(a.y - b.y) + square(a.z - b.z);
}

bool lure(EntityKind kind, const ItemStack& item) {
    if (kind == EntityKind::strider)
        return item.item == items::warped_fungus || item.item == items::warped_fungus_on_a_stick;
    if (kind == EntityKind::hoglin) return item.item == items::crimson_fungus;
    if (kind == EntityKind::camel) return item.item == items::cactus;
    if (llama_kind(kind)) return item.item == items::hay_block;
    if (undead_horse(kind)) return false;
    return item.item == items::golden_apple || item.item == items::enchanted_golden_apple ||
           item.item == items::golden_carrot;
}

bool eligible(const Entity& e) {
    if (e.returns || !(e.mob().health > 0)) return false;
    const auto& a = e.mob().equipped();
    if (a.profile.age || !a.profile.love || a.riders[0] != PlayerKey{}) return false;
    if (e.kind == EntityKind::mule || undead_horse(e.kind)) return false;
    if (wild_kind(e.kind)) return care::ready(e);
    if (equine(e.kind))
        return std::get<MountData>(a.profile.data).tame &&
               (llama_kind(e.kind) || e.mob().health >= ground_body(e).health);
    return true;
}

bool pair(EntityKind a, EntityKind b) {
    return a == b || (llama_kind(a) && llama_kind(b)) ||
           (a == EntityKind::donkey && b == EntityKind::horse) ||
           (a == EntityKind::horse && b == EntityKind::donkey);
}

void reset(EquipmentState& a) {
    a.courtship = 0;
    a.mate = {};
}

void cooldown(Entity& e) {
    auto& a = e.mob().edit_equipped();
    reset(a);
    a.profile.age = 6000;
    a.profile.love = 0;
    a.profile.love_cause = {};
}

// Reserve the family and the entire possible experience split together.
// A failed reservation leaves both parents available on the next turn.
std::optional<Vec3> breed(RuleContext& ctx, Entity& e) {
    auto& a = e.mob().edit_equipped();
    const Entity* partner{};
    double best = 64.;
    for (auto id : entities_intersecting(ctx, entity_box(e).inflate(8., 8., 8.))) {
        if (id == e.id || (a.mate.value && a.mate != id)) continue;
        const auto* candidate = ctx.peek_entity(id);
        if (!candidate || !pair(e.kind, candidate->kind) || !eligible(*candidate) || ctx.vehicle_of(id).value) continue;
        const auto& other = candidate->mob().equipped();
        if (other.mate.value && other.mate != e.id) continue;
        const auto distance = apart(candidate->position, e.position);
        if (distance > best || (distance == best && partner && partner->id < id)) continue;
        best = distance;
        partner = candidate;
    }
    if (!partner) {
        reset(a);
        return {};
    }
    if (!a.mate.value && !woodland::nursery(ctx,e)) return {};
    if (!a.mate.value) {
        a.mate = partner->id;
        if (wild_kind(e.kind) || equine(e.kind) || e.kind == EntityKind::strider) a.courtship = 58;
        else {
            auto random = own_random(e);
            a.courtship = static_cast<std::uint8_t>(60 + random.next_int(51));
            keep_random(e, random);
        }
    }
    const auto destination = best > 4. ? partner->position : e.position;
    if (a.courtship) --a.courtship;
    if (a.courtship || best >= 9.) return destination;
    const bool loot = ctx.game_rule("doMobLoot") != 0;
    if (!ctx.final_ids() || !ctx.can_spawn_linked(loot ? 4 : 1)) return destination;
    const auto cause = a.profile.love_cause != PlayerKey{} ? a.profile.love_cause :
        partner->mob().equipped().profile.love_cause;
    auto random = own_random(e);
    const auto kind = e.kind;
    const auto at = e.position;
    const auto mate = partner->id;
    const bool lays = kind == EntityKind::turtle || kind == EntityKind::frog || kind == EntityKind::sniffer;
    std::optional<Entity> baby;
    if (!lays) baby = detail::equipped::offspring(e, *partner, random, ctx.bundle().protocol == 769);
    if (kind == EntityKind::wolf) {
        auto draw = random.state();
        const auto tint = animal::collar_color(wildlife::as<wildlife::Wolf>(a.profile).collar,
            wildlife::as<wildlife::Wolf>(partner->mob().equipped().profile).collar, draw, ctx.data());
        wildlife::as<wildlife::Wolf>(baby->mob().edit_equipped().profile).collar = tint;
        random = LevelRandom::from_state(draw);
    }
    if (kind == EntityKind::turtle) wildlife::as<wildlife::Turtle>(a.profile).egg = true;
    if (kind == EntityKind::frog) wildlife::as<wildlife::Frog>(a.profile).pregnant = true;
    const auto reward = loot ? 1 + random.next_int(7) : 0;
    keep_random(e, random);
    cooldown(e);
    // The earlier turn advances its age after breeding. The second
    // parent's regular turn still owns its own age transition.
    if ((equine(e.kind) || e.kind == EntityKind::strider) && ctx.bundle().protocol == 769)
        --e.mob().edit_equipped().profile.age;
    cooldown(*ctx.entity(partner->id));
    // Both finish the way to where the other one is now (nav_water).
    if (best > 4.) {
        const auto there = partner->position;
        finish_courtship(ctx, *ctx.entity(partner->id), e.position);
        finish_courtship(ctx, e, there);
    }
    status(ctx, e, 18);
    if (baby) {
        const auto id = ctx.spawn_entity(*baby);
        record_spawn(ctx, id, *baby);
    } else if (kind == EntityKind::sniffer) {
        if (!e.mob().silent) ctx.record(TraceKind::sniffer_lay, block_of(at), e.id.value);
        const auto x = ctx.random_double() * .2 - .1;
        const auto z = ctx.random_double() * .2 - .1;
        spawn_dropped(ctx, block_of(at), at, {x, .2, z}, {items::sniffer_egg, 1}, 10);
    }
    if (cause != PlayerKey{} && ctx.presence_of(cause)) {
        statistics::award(ctx, ctx.player(cause), "minecraft:animals_bred");
        // Those that lay eggs or carry them have parents and no child yet
        // (probe progress/event_facts).
        Criterion fact{.trigger = "minecraft:bred_animals"};
        if (baby) criteria::name(fact, *baby);
        else fact.at = block_of(at), fact.target = at;
        criteria::parents(fact, e, *ctx.peek_entity(mate));
        ctx.credit(cause, std::move(fact));
    }
    if (reward) award_experience(ctx, baby ? baby->position : at, reward);
    return {};
}
} // namespace

std::optional<Vec3> herd(RuleContext& ctx, Entity& body) {
    auto& m = body.mob();
    auto& a = m.edit_equipped();
    if (!m.health || m.no_ai || ctx.vehicle_of(body.id).value || a.riders[0] != PlayerKey{}) {
        reset(a);
        return {};
    }
    // First the rest of the way to its mate, then the search for a nest.
    if (ctx.bundle().rules->id == portal_rules && finishing(body)) return {};
    if (auto place = care::site(ctx, body)) return place;
    if (eligible(body)) return breed(ctx, body);
    reset(a);
    std::optional<Vec3> goal;
    const auto follows = [&](const ItemStack& hand) {
        if (!wild_kind(body.kind)) return lure(body.kind, hand);
        if (body.kind == EntityKind::wolf && hand.item == items::bone)
            return wildlife::as<wildlife::Wolf>(a.profile).owner == PlayerKey{};
        return care::food_for(body.kind, hand.item, ctx.bundle().protocol == 772);
    };
    double best = 100.;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto distance = apart(body.position, p.position);
        if (distance >= best) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead ||
            (!follows(inv->slots[hotbar_first + inv->avatar->held]) &&
             !follows(inv->slots[offhand_slot]))) continue;
        best = distance;
        goal = p.position;
    }
    if (goal) return best < 6.25 ? body.position : goal;
    if (!a.profile.young()) return {};
    best = 64.;
    for (auto id : entities_intersecting(ctx, entity_box(body).inflate(8., 4., 8.))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind != body.kind || other->returns || !other->mob().health ||
            other->mob().equipped().profile.young()) continue;
        const auto distance = apart(body.position, other->position);
        if (distance < best) {
            best = distance;
            goal = other->position;
        }
    }
    return best >= 9. ? goal : std::nullopt;
}
} // namespace circuit::gameplay::detail::mounts
