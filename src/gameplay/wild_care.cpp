// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "wild_care.hpp"
#include "internal.hpp"
#include "creeper_hit.hpp"
#include "mount.hpp"
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <algorithm>
#include <array>

namespace circuit::gameplay::detail::care {
using namespace contracts;
using namespace contracts::wildlife;

bool food_for(EntityKind k, std::uint16_t item, bool modern) {
    using namespace items;
    constexpr std::array meat{beef, chicken, cooked_beef, cooked_chicken, cooked_mutton, cooked_porkchop,
                             cooked_rabbit, mutton, porkchop, rabbit, rotten_flesh, cod, cooked_cod, salmon,
                             cooked_salmon, tropical_fish, pufferfish, rabbit_stew};
    constexpr std::array seeds{wheat_seeds, melon_seeds, pumpkin_seeds, beetroot_seeds, torchflower_seeds, pitcher_pod};
    constexpr std::array blossoms{dandelion, open_eyeblossom, poppy, blue_orchid, allium, azure_bluet, red_tulip,
        orange_tulip, white_tulip, pink_tulip, oxeye_daisy, cornflower, lily_of_the_valley, wither_rose,
        torchflower, sunflower, lilac, peony, rose_bush, pitcher_plant, flowering_azalea_leaves,
        flowering_azalea, mangrove_propagule, cherry_leaves, pink_petals, chorus_flower, spore_blossom};
    const auto has = [item](const auto& a) { return std::ranges::find(a, item) != a.end(); };
    switch (k) {
    case EntityKind::parrot: return has(seeds);
    case EntityKind::wolf: return has(meat);
    case EntityKind::ocelot: return item == cod || item == salmon;
    case EntityKind::dolphin: return item == cod || item == salmon || item == cooked_cod ||
                                      item == cooked_salmon || item == tropical_fish || item == pufferfish;
    case EntityKind::turtle: return item == seagrass;
    case EntityKind::axolotl: return item == tropical_fish_bucket;
    case EntityKind::frog: case EntityKind::tadpole: return item == slime_ball;
    case EntityKind::bee: return has(blossoms) || (modern && (item == wildflowers || item == cactus_flower));
    case EntityKind::armadillo: return item == spider_eye;
    case EntityKind::goat: case EntityKind::mooshroom: return item == wheat;
    case EntityKind::panda: return item == bamboo;
    case EntityKind::fox: return item == sweet_berries || item == glow_berries;
    case EntityKind::rabbit: return item == carrot || item == golden_carrot || item == dandelion;
    case EntityKind::sniffer: return item == torchflower_seeds;
    default: return false;
    }
}

bool ready(const Entity& actor) {
    const auto& p = actor.mob().equipped().profile;
    if (actor.kind == EntityKind::wolf) {
        const auto& w = as<Wolf>(p);
        return w.owner != PlayerKey{} && !w.sitting;
    }
    if (actor.kind == EntityKind::turtle) return !as<Turtle>(p).egg;
    if (actor.kind == EntityKind::frog) return !as<Frog>(p).pregnant;
    if (actor.kind == EntityKind::parrot || actor.kind == EntityKind::polar_bear) return false;
    return wild_love(ground_species(actor.kind));
}

namespace {
void take(RuleContext& ctx, PlayerKey key, std::uint8_t slot, std::uint16_t left) {
    auto& user = ctx.player(key);
    auto& hand = user.slots[slot];
    if (!--hand.count) hand = left ? ItemStack{left, 1} : ItemStack{};
    else if (left) add_to_player(ctx, user, {left, 1}, hotbar_first + user.avatar->held);
    record_slot(ctx, user, slot);
}

void expose(EquipmentProfile& p, GearAttribute attr) {
    if (std::ranges::find(p.attributes, attr) == p.attributes.end()) p.attributes.push_back(attr);
}
} // namespace

Plan interact(RuleContext& ctx, const PlayerUseAnimal& c, const Entity& actor, std::uint8_t slot,
              const ItemStack& held, bool creative, Vec3 eye, std::uint64_t admission) {
    if (auto action = products(ctx, c, actor, slot, held, creative, eye, admission)) return std::move(*action);
    const auto key = c.player;
    const auto kind = actor.kind;
    const auto type = ground_species(kind);
    const bool food_item = food_for(kind, held.item, ctx.bundle().protocol == 772);
    if (food_item && kind == EntityKind::armadillo && as<Armadillo>(actor.mob().equipped().profile).state)
        return std::unexpected(ErrorCode::not_usable);
    Entity next = actor;
    auto& m = next.mob();
    auto& state = m.edit_equipped();
    auto& p = state.profile;
    auto& data = std::get<Data>(p.data);
    auto* wolf = std::get_if<Wolf>(&data);
    auto* parrot = std::get_if<Parrot>(&data);
    // progress/interaction_items records the hand and the interaction for
    // these meals. Leave the animal's timers and pose alone.
    const bool wild_beef = wolf && wolf->owner == PlayerKey{} && !wolf->anger &&
                           (held.item == items::beef || held.item == items::cooked_beef);
    if (!p.age && (wild_beef || (kind == EntityKind::panda && food_item && p.love)))
        return [&ctx, key, slot, creative] {
            if (!creative) take(ctx, key, slot, 0);
        };
    const auto dye = wool::dye_color(held.item);
    bool consume = true, sound{}, poison{};
    std::uint8_t status{};
    std::uint16_t left{};
    if ((wolf && wolf->owner == PlayerKey{} && !wolf->anger && held.item == items::bone) ||
        (parrot && parrot->owner == PlayerKey{} && food_item)) {
        auto random = own_random(next);
        const bool success = !random.next_int(wolf ? 3 : 10);
        keep_random(next, random);
        status = success ? 7 : 6;
        sound = parrot;
        if (success) {
            m.persistent = true;
            m.victim = {};
            m.activity.target = {};
            if (wolf) {
                wolf->owner = key;
                wolf->sitting = wolf->tamed_health = true;
                expose(p, GearAttribute::health);
                m.health = 40.f;
            } else parrot->owner = key;
        }
    } else if (kind == EntityKind::ocelot && food_item && !m.no_ai && !as<Ocelot>(p).trusting) {
        auto random = own_random(next);
        as<Ocelot>(p).trusting = !random.next_int(3);
        keep_random(next, random);
        status = as<Ocelot>(p).trusting ? 41 : 40;
        m.victim = {};
    } else if (parrot && held.item == items::cookie) {
        poison = true;
    } else if (wolf && wolf->owner != PlayerKey{} && food_item && m.health < p.maximum(type)) {
        int nutrition = 1;
        if (held.item != items::rabbit_stew) {
            if (const auto* meal = food::of(held.item)) nutrition = meal->nutrition;
            if (!held.components.empty()) {
                const auto* game = ctx.data();
                if (!game || !game->consumption_of) return std::unexpected(ErrorCode::unsupported);
                const auto custom = game->consumption_of(held);
                if (!custom || !custom->food || custom->nutrition < 0) return std::unexpected(ErrorCode::unsupported);
                nutrition = custom->nutrition;
            }
        } else left = items::bowl;
        m.health = std::min(p.maximum(type), m.health + 2.f * nutrition);
    } else if (wolf && wolf->owner == key && dye) {
        if (wolf->collar == *dye) return std::unexpected(ErrorCode::not_usable);
        wolf->collar = *dye;
    } else if (kind == EntityKind::bee && (held.item == items::wither_rose || held.item == items::open_eyeblossom)) {
        LivingState status_effects;
        status_effects.effects = next.animal_effects();
        const bool rose = held.item == items::wither_rose;
        if (living::give(status_effects, rose ? 19 : 18, {0, rose ? 40 : 25}) &&
            !next.set_splash_effects(std::move(status_effects.effects))) return std::unexpected(ErrorCode::not_usable);
    } else if (kind == EntityKind::tadpole && food_item) {
        const auto remaining = std::max<std::int64_t>(0, 24000LL - p.age);
        p.age += static_cast<std::int32_t>(remaining / 200 * 20);
    } else if (food_item && kind != EntityKind::parrot && p.age < 0 && kind != EntityKind::frog) {
        const auto grow = (-std::int64_t{p.age} / 200) * 20;
        if (grow > INT32_MAX - p.forced_age) return std::unexpected(ErrorCode::not_usable);
        p.age += static_cast<std::int32_t>(grow);
        p.forced_age += static_cast<std::int32_t>(grow);
        sound = true;
    } else if (kind == EntityKind::dolphin && food_item) {
        as<Dolphin>(p).fed = true;
        as<Dolphin>(p).treasure = {};
        sound = true;
    } else if (food_item && !parrot && !p.age && !p.love && wild_love(type) &&
               (!wolf || (wolf->owner != PlayerKey{} && !wolf->sitting)) &&
               (kind != EntityKind::turtle || !as<Turtle>(p).egg) &&
               (kind != EntityKind::frog || !as<Frog>(p).pregnant)) {
        p.love = 600;
        p.love_cause = key;
        status = 18;
        sound = true;
    } else if ((wolf && wolf->owner == key) || (parrot && parrot->owner == key && actor.on_ground)) {
        auto& sitting = wolf ? wolf->sitting : parrot->sitting;
        sitting = !sitting;
        if (wolf) {
            wolf->following = false;
            wolf->anger = 0;
            wolf->angry_at = {};
        } else parrot->following = false;
        m.victim = {};
        m.activity.target = {};
        state.courtship = 0;
        state.mate = {};
        consume = false;
    } else return std::unexpected(ErrorCode::not_usable);
    if (consume && held.item == items::tropical_fish_bucket) left = items::water_bucket;
    if (consume && held.item == items::rabbit_stew) left = items::bowl;
    if (sound && kind != EntityKind::dolphin && kind != EntityKind::armadillo &&
        kind != EntityKind::fox && kind != EntityKind::parrot) sound = false;
    if (entity_payload_fault(next)) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, key, slot, next = std::move(next), consume, creative, left, status, sound, poison] {
        *ctx.entity(next.id) = next;
        if (consume && !creative) take(ctx, key, slot, left);
        if (status) mounts::status(ctx, next, status);
        if (status == 7)
            ctx.credit(key, criteria::about("minecraft:tame_animal", next));
        if (sound && !next.mob().silent)
            ctx.record(TraceKind::wild_eat, block_of(next.position), next.id.value, std::to_underlying(next.kind));
        if (poison) {
            expose_hostile_mob(ctx, next.id, TraceKind::animal_magic_hurt, 1000.f);
            if (const auto* bird = ctx.peek_entity(next.id); bird && !bird->mob().health)
                ctx.credit(key, criteria::about("minecraft:player_killed_entity", *bird));
        }
    };
}
} // namespace circuit::gameplay::detail::care
