// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "creeper.hpp"
#include "equipped_life.hpp"
#include "egg_dispenser.hpp"
#include "fish_spawn.hpp"
#include "statistics.hpp"
#include "zombie.hpp"
#include "village_command.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/creature_egg.hpp>
#include "passive_spawn.hpp"
#include "sensor.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>

namespace circuit::gameplay::detail {

namespace {
using contracts::AnimalVariant;
using contracts::ErrorCode;
using contracts::PlayerKey;
using Plan = contracts::Result<std::function<void()>>;

struct Hand {
    PlayerKey player;
    std::uint8_t slot;
    EntityKind kind;
    bool consume;
    contracts::ComponentPatch name;
    std::optional<EggData> profile;

    void label(Entity& body, bool placed) const {
        // Only a placement applies embedded entity fields. A matching
        // offspring inherits the item's own display name, if any.
        const auto* data = placed && profile ? &*profile : nullptr;
        const auto& text = data && !data->name.empty() ? data->name : name;
        const bool visible = data && data->visible;
        if ((!text.empty() || visible) && !body.set_animal_name(text, visible))
            throw std::logic_error("invalid checked egg name");
    }

    void finish(RuleContext& ctx) const {
        if (!consume) return;
        auto& inv = ctx.player(player);
        if (--inv.slots[slot].count == 0) inv.slots[slot] = {};
        record_slot(ctx, inv, slot);
    }
};

std::optional<Hand> resolve_egg(RuleContext& ctx, const ItemStack& held, PlayerKey player,
                                std::uint8_t slot, bool consume) {
    const auto kind = spawn_egg_kind(held.item);
    if (!kind) return {};
    const auto protocol = ctx.bundle().protocol;
    const auto type = EggData::component(protocol);
    std::optional<EggData> profile;
    if (type && std::ranges::any_of(held.components.added(), [&](const auto& f) { return f.type == *type; })) {
        const auto* game = ctx.data();
        if (!game || !game->egg_data_of || held.components.protocol() != protocol) return {};
        profile = game->egg_data_of(held.components);
        if (!profile || (!animal_species(profile->kind) && !creature_egg(profile->kind) &&
                         profile->kind != EntityKind::endermite) ||
            (!profile->name.empty() && (profile->name.protocol() != protocol || !AnimalName::valid_text(profile->name))))
            return {};
    }
    if (protocol != 772 && (*kind == EntityKind::happy_ghast ||
        (profile && profile->kind == EntityKind::happy_ghast))) return {};
    const auto name = animal_item_name(held, protocol, profile.has_value());
    if (!name) return {};
    return Hand{player, slot, profile ? profile->kind : *kind, consume, *name, std::move(profile)};
}

std::optional<Hand> current(RuleContext& ctx, PlayerKey player, std::uint8_t slot) {
    const auto* inv = ctx.peek_player(player);
    const auto here = ctx.presence_of(player);
    if (!inv || !inv->avatar || !here || here->spectator || ctx.bundle().rules->id != contracts::portal_rules)
        return {};
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at ||
        a.dimension != ctx.dimension() || a.position != here->position || a.held > 8 || a.held != here->held ||
        (slot != contracts::offhand_slot && slot != contracts::hotbar_first + a.held) ||
        (a.game_mode != 1 && !survival_like(a.game_mode)))
        return {};
    return resolve_egg(ctx, inv->slots[slot], player, slot, a.game_mode != 1);
}

bool can_add(RuleContext& ctx, contracts::Vec3 feet) {
    return contracts::within_border(feet) && entity_level(ctx, feet.y) &&
           ctx.chunk_generation(contracts::chunk_of(contracts::block_of(feet))) &&
           ctx.final_ids() && ctx.can_spawn_linked(1);
}

bool can_apply(const RuleContext& ctx, const EggData& data) {
    if (creature_egg(data.kind)) return valid_creature_egg(data, ctx.bundle().protocol);
    if (data.creature != EggData::Creature{}) return false;
    if (data.kind == EntityKind::endermite)
        return !data.age && !data.color && !data.variant && !data.egg_lay_time &&
               data.lifetime < EndermitePayload::expires;
    if (data.lifetime || (data.color && (data.kind != EntityKind::sheep || *data.color > 15)) ||
        (data.egg_lay_time && data.kind != EntityKind::chicken) ||
        (data.variant && (ctx.bundle().protocol != 772 || data.kind == EntityKind::sheep ||
                          *data.variant > AnimalVariant::cold))) return false;
    // A complete stationary profile and configured walking adults currently
    // use Overworld origins. Other levels can keep plain placements and
    // grow a child with the existing local offspring history.
    return ctx.dimension() == contracts::DimensionId::overworld ||
           (!data.no_ai && (data.age < 0 || (!data.no_gravity && !data.persistent)));
}

void apply_stock(Entity& body, const EggData& data, float yaw, contracts::DimensionId level) {
    auto& stock = body.animal();
    if (data.variant) stock.variant = *data.variant;
    if (data.egg_lay_time) stock.timers.egg_lay_time = *data.egg_lay_time;
    if (data.color) stock.wool_color = *data.color;
    stock.timers.age = data.age;
    if (level != contracts::DimensionId::overworld && data.age >= 0) return;
    stock.timers.no_ai = data.no_ai;
    stock.no_gravity = data.no_gravity;
    if (data.no_ai || data.age < 0) {
        stock.activity = {};
        if (!data.no_ai) stock.activity.origin = animal::BreedOrigin::born;
    }
    AnimalTraits traits;
    traits.mobile = !data.no_ai;
    traits.persistent = data.persistent;
    traits.held_motion = data.no_ai && !data.no_gravity;
    traits.floating = !data.no_ai && data.no_gravity;
    traits.yaw = yaw;
    if (!body.set_animal_traits(traits)) throw std::logic_error("invalid checked egg traits");
}

// These bodies first roll the same profile as an unconfigured spawn.
// Explicit entity fields replace individual choices after preparation.
void place_creature(RuleContext& ctx, Entity& body, const Hand& hand, float yaw) {
    const auto apply = [&](auto& mob) {
        mob.yaw = mob.head_yaw = yaw > 180.f ? yaw - 360.f : yaw;
        if (!hand.profile) return;
        const auto& data = *hand.profile;
        const auto& c = data.creature;
        mob.health = c.health.value_or(mob.health);
        mob.left_handed = c.left_handed.value_or(static_cast<bool>(mob.left_handed));
        mob.persistent = data.persistent;
        mob.no_ai = data.no_ai;
        mob.no_gravity = data.no_gravity;
        mob.invulnerable = c.invulnerable;
        mob.silent = c.silent;
        mob.glowing = c.glowing;
    };
    if (body.undead_family()) {
        prepare_undead(ctx, body);
        auto& mob = body.undead();
        apply(mob);
        if (!hand.profile) return;
        const auto& c = hand.profile->creature;
        mob.can_pick_up_loot = c.pick_up.value_or(mob.can_pick_up_loot);
        if (body.zombie_family()) {
            auto& zombie = body.zombie();
            zombie.baby = c.baby.value_or(zombie.baby);
            zombie.can_break_doors = c.break_doors.value_or(zombie.can_break_doors);
        } else if (body.kind == EntityKind::bogged) {
            body.skeleton().sheared = c.sheared;
        }
    } else if (body.has_ground_body()) {
        prepare_hostile_mob(ctx, body);
        apply(body.hostile_mob());
        if (!hand.profile) return;
        if (body.slime_family()) {
            auto& m = body.mob();
            // The randomized spawn's maximum applies when loading the
            // egg's Health. Size is read afterwards. The first living
            // update enforces the replacement size's maximum.
            m.health = std::min(m.health, m.slime.maximum());
            const auto& input = hand.profile->creature;
            m.slime.size = input.slime_size.value_or(m.slime.size);
            m.slime.was_on_ground = input.was_on_ground;
        }
        if (body.kind == EntityKind::iron_golem)
            body.mob().player_created = hand.profile->creature.player_created;
        if (body.kind == EntityKind::witch && hand.profile->creature.can_join_raid)
            body.mob().edit_witch().can_join_raid = *hand.profile->creature.can_join_raid;
        if (body.kind == EntityKind::cat) {
            auto& cat = body.mob().edit_cat();
            const auto picked = cat.profile.variant;
            cat.profile = hand.profile->creature.cat;
            if (!hand.profile->creature.cat_variant) cat.profile.variant = picked;
            cat.sitting_pose = cat.profile.sitting && cat.profile.owner.has_value();
        }
        if (body.kind == EntityKind::ghast && hand.profile->creature.power)
            body.mob().edit_airborne().power = *hand.profile->creature.power;
        if (body.kind != EntityKind::creeper) return;
        auto& mob = body.creeper();
        const auto& c = hand.profile->creature;
        mob.fuse = c.fuse.value_or(mob.fuse);
        mob.explosion_radius = c.radius.value_or(mob.explosion_radius);
        mob.ignited = c.ignited;
        mob.powered = c.powered;
    } else {
        prepare_fish(ctx, body, UINT32_MAX);
        auto& mob = body.fish();
        apply(mob);
        if (!hand.profile) return;
        const auto& c = hand.profile->creature;
        mob.variant = c.pattern.value_or(mob.variant);
        mob.from_bucket = c.from_bucket;
        mob.puff = c.puff;
    }
}

Plan place_entity(RuleContext& ctx, Hand hand, contracts::Vec3 feet, bool on_block = false) {
    if (!can_add(ctx, feet) || (hand.profile && !can_apply(ctx, *hand.profile)))
        return std::unexpected(ErrorCode::not_usable);
    auto climate = AnimalVariant::temperate;
    if (animal_species(hand.kind) && ctx.bundle().protocol == 772) {
        const auto biome = ctx.biome_at(contracts::block_of(feet));
        if (biome.empty()) return std::unexpected(ErrorCode::not_usable);
        climate = animal::climate_variant(biome);
    }
    return [&ctx, hand, feet, climate, on_block] {
        Entity body{hand.kind};
        body.position = feet;
        const auto yaw = 360.F * ctx.random_float();
        if (creature_egg(hand.kind)) {
            place_creature(ctx, body, hand, yaw);
        } else if (hand.kind == EntityKind::endermite) {
            auto& mite = body.endermite();
            mite.yaw = mite.head_yaw = yaw;
            if (hand.profile) {
                EndermiteTraits traits;
                traits.no_ai = hand.profile->no_ai;
                traits.no_gravity = hand.profile->no_gravity;
                traits.persistent = hand.profile->persistent;
                if (!body.set_endermite_traits(traits)) throw std::logic_error("invalid checked endermite traits");
                mite.set_lifetime(hand.profile->lifetime);
            }
            keep_random(body, LevelRandom{ctx.random_draws([](LevelRandom& random) { return random.next_long(); })});
        } else {
            auto& stock = body.animal();
            // Overworld walkers use the normal origin and explicit
            // persistence. Other dimensions retain the local egg origins.
            using enum animal::BreedOrigin;
            const bool cow = hand.kind == EntityKind::cow;
            stock.activity.origin = local_origin(hand.kind, ctx.dimension(), cow ? mobile : walking_flock);
            stock.activity.yaw = yaw;
            if (hand.kind == EntityKind::sheep) stock.wool_color = animal::coat(ctx.random_int(animal::coat_draws), climate);
            else stock.variant = climate;
            if (hand.kind == EntityKind::chicken) stock.timers.egg_lay_time = 6000 + ctx.random_int(6000);
            // Keep the same random consumption as the unconfigured egg.
            if (hand.profile) apply_stock(body, *hand.profile, yaw, ctx.dimension());
            else if (ctx.dimension() == contracts::DimensionId::overworld) {
                // An ordinary egg, even a named one, produces a member
                // of the local population. A later name tag can exempt it.
                AnimalTraits traits;
                traits.mobile = true;
                traits.persistent = false;
                if (!body.set_animal_traits(traits)) throw std::logic_error("invalid egg population traits");
            }
        }
        hand.label(body, true);
        const auto id = ctx.spawn_entity(body);
        record_spawn(ctx, id, *ctx.peek_entity(id));
        vibration::player_event(ctx, vibration::Event::entity_place, feet, hand.player);
        ctx.record(TraceKind::spawn_egg_sound, contracts::block_of(feet), id.value, hand.player.hi, hand.player.lo);
        if (on_block && hand.consume) {
            auto& inv = ctx.player(hand.player);
            statistics::item(ctx, inv, statistics::used, inv.slots[hand.slot].item);
        }
        hand.finish(ctx);
    };
}

contracts::Vec3 landing(RuleContext& ctx, EntityKind kind, BlockPos target, bool check_support) {
    const auto release = ctx.bundle().schema.content_release;
    // Descend a cell from above the target. An upward face also checks
    // the support itself, so slabs and fences give different feet heights.
    const auto box = entity_box(Entity{kind});
    const int depth = check_support ? 1 : 0;
    double height = target.y - depth;
    for (int dy = 0; dy <= depth; ++dy) {
        const auto cell = dy ? target.relative(Direction::down) : target;
        for (const auto& shape : physics::collision_boxes(ctx.block(cell), release)) {
            if (shape.max_x <= .5 + box.min_x || shape.min_x >= .5 + box.max_x ||
                shape.max_z <= .5 + box.min_z || shape.min_z >= .5 + box.max_z)
                continue;
            const double surface = cell.y + shape.max_y;
            if (surface <= target.y + 1) height = std::max(height, surface);
        }
    }
    return {target.x + .5, height, target.z + .5};
}

Plan retarget(RuleContext& ctx, Hand hand, BlockPos pos) {
    const auto* cage = ctx.peek_block_entity(pos);
    // Player placement creates an empty record. Anvil may omit it. Both
    // represent the same cage. Keep explicit choices and custom data safe.
    if (cage && !cage->spawner) {
        BlockEntity empty{};
        empty.kind = BlockType::other;
        empty.order = cage->order;
        if (*cage != empty) return std::unexpected(ErrorCode::not_usable);
    } else if (cage && !cage->spawner->valid()) return std::unexpected(ErrorCode::not_usable);
    if (cage && cage->plan) {
        contracts::cage_plan::Candidate plain;
        plain.creature.id = cage->plan->current.creature.id;
        if (!cage->plan->potentials.empty() || cage->plan->current != plain)
            return std::unexpected(ErrorCode::not_usable);
    }
    if (ctx.dimension() != contracts::DimensionId::overworld || (!cage && !ctx.available_block_entity_order()))
        return std::unexpected(ErrorCode::not_usable);
    // A cage placed without data has the default times and ranges.
    auto next = cage && cage->spawner ? *cage->spawner : contracts::PassiveSpawner{};
    if (!set_spawner_target(next, hand.kind)) return std::unexpected(ErrorCode::not_usable);
    // The first egg sets SpawnData but leaves SpawnPotentials empty.
    // Preserve that distinction from a configured single-choice cage.
    contracts::cage_plan::Record choices;
    if (!cage || !cage->spawner || cage->plan) {
        contracts::cage_plan::Plan plan;
        plan.current.creature.id = entity_kind_name(hand.kind);
        choices = contracts::cage_plan::Record(std::move(plan));
    }
    return [&ctx, hand, pos, next, choices] {
        // Re-selection still sends a tile update. Only the resolved id
        // enters the cage. Egg names and explicit actor fields stay out.
        if (!ctx.peek_block_entity(pos)) ctx.create_block_entity(pos, BlockType::other);
        auto& target = *ctx.block_entity(pos);
        target.spawner = next;
        target.plan = choices;
        ctx.record(TraceKind::spawner_reset, pos, 1, 2);
        hand.finish(ctx);
    };
}
} // namespace

bool dispense_egg(RuleContext& ctx, BlockPos front, Direction facing, const ItemStack& stack) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !in_world(ctx.world(), front) ||
        !ctx.chunk_generation(contracts::chunk_of(front))) return false;
    const auto hand = resolve_egg(ctx, stack, {}, 0, false);
    if (!hand) return false;
    // A downward-facing dispenser uses the front cell's base directly.
    const auto feet = facing == Direction::down
        ? contracts::Vec3{front.x + .5, static_cast<double>(front.y), front.z + .5}
        : landing(ctx, hand->kind, front, false);
    auto plan = place_entity(ctx, *hand, feet);
    if (!plan) return false;
    (*plan)();
    return true;
}

Plan plan_spawn_egg(RuleContext& ctx, const contracts::PlayerUse& use, BlockState clicked) {
    const auto hand = current(ctx, use.player, use.slot);
    if (!hand) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    if (is_passive_spawner(clicked)) return retarget(ctx, *hand, use.pos);
    const auto release = ctx.bundle().schema.content_release;
    const bool adjacent = !physics::collision_boxes(clicked, release).empty();
    if (adjacent && !(use.reach & 2)) return std::unexpected(ErrorCode::out_of_reach);
    const auto target = adjacent ? use.pos.relative(use.face) : use.pos;
    if (!in_world(ctx.world(), target) || !ctx.chunk_generation(contracts::chunk_of(target)))
        return std::unexpected(ErrorCode::not_usable);

    return place_entity(ctx, *hand, landing(ctx, hand->kind, target, adjacent && use.face == Direction::up), true);
}

Plan plan_spawn_egg(RuleContext& ctx, const contracts::PlayerUseItem& use, BlockPos source) {
    const auto hand = current(ctx, use.player, use.slot);
    if (!hand || use.reach > (hand->consume ? 4.5 : 5.)) return std::unexpected(ErrorCode::not_usable);
    return place_entity(ctx, *hand, {source.x + .5, static_cast<double>(source.y), source.z + .5});
}

Plan plan_spawn_offspring(RuleContext& ctx, PlayerKey player, std::uint8_t slot, const Entity& parent) {
    const auto hand = current(ctx, player, slot);
    if (!hand || parent.kind != hand->kind || !can_add(ctx, parent.position))
        return std::unexpected(ErrorCode::not_usable);
    if (equine(parent.kind) || parent.kind == EntityKind::camel ||
        parent.kind == EntityKind::hoglin || parent.kind == EntityKind::piglin ||
        parent.kind == EntityKind::zoglin || parent.kind == EntityKind::strider ||
        parent.kind == EntityKind::happy_ghast || parent.kind == EntityKind::cat ||
        (wild_kind(parent.kind) && parent.kind != EntityKind::frog && parent.kind != EntityKind::tadpole &&
         contracts::wild_age(ground_species(parent.kind)))) {
        return [&ctx, hand = *hand, parent] {
            auto child = ctx.random_draws([&](LevelRandom& r) {
                return equipped::offspring(parent, parent, r, ctx.bundle().protocol == 769);
            });
            hand.label(child, false);
            const auto id = ctx.spawn_entity(child);
            record_spawn(ctx, id, *ctx.peek_entity(id));
            ctx.record(TraceKind::spawn_egg_child, contracts::block_of(child.position),
                       hand.slot == contracts::offhand_slot, hand.player.hi, hand.player.lo);
            hand.finish(ctx);
        };
    }
    if (parent.zombie_family() || parent.kind == EntityKind::villager) {
        const bool worker = parent.kind == EntityKind::villager;
        const auto type = worker ? parent.resident().profile.data.type : contracts::VillagerType::plains;
        // Direct interaction creates a new infant. Equipment, persistent
        // work memories and the placement data on the egg are not copied.
        return [&ctx, hand = *hand, feet = parent.position, worker, type] {
            Entity child{hand.kind};
            child.position = feet;
            if (worker) {
                prepare_hostile_mob(ctx, child);
                auto& baby = child.edit_resident();
                baby.age = -24000;
                auto random = own_random(child);
                if (random.next_float() >= .25f) baby.profile.data.type = type;
                keep_random(child, random);
            } else {
                child.zombie().baby = true;
                child.zombie().head_yaw = ctx.random_float() * 6.2831855f;
                if (child.kind == EntityKind::zombie_villager)
                    prepare_resident(ctx, child, false, ctx.bundle().protocol == 769);
            }
            hand.label(child, false);
            const auto id = ctx.spawn_entity(child);
            record_spawn(ctx, id, *ctx.peek_entity(id));
            ctx.record(TraceKind::spawn_egg_child, contracts::block_of(feet), hand.slot == contracts::offhand_slot,
                       hand.player.hi, hand.player.lo);
            hand.finish(ctx);
        };
    }
    if (!animal_species(parent.kind) || !breeding_host(parent.kind, animal::BreedOrigin::born, ctx.dimension()))
        return std::unexpected(ErrorCode::not_usable);
    // A matching child copies the parent's appearance, even from a baby.
    // This path does not court, mature, heal or otherwise edit the parent.
    return [&ctx, hand = *hand, feet = parent.position, color = parent.animal().wool_color,
            variant = parent.animal().variant] {
        Entity child{hand.kind};
        child.position = feet;
        auto& baby = child.animal();
        baby.activity.origin = animal::BreedOrigin::born;
        baby.timers.age = -24000;
        baby.wool_color = color;
        baby.variant = variant;
        if (hand.kind == EntityKind::chicken) baby.timers.egg_lay_time = 6000 + ctx.random_int(6000);
        hand.label(child, false);
        const auto id = ctx.spawn_entity(child);
        record_spawn(ctx, id, *ctx.peek_entity(id));
        ctx.record(TraceKind::spawn_egg_child, contracts::block_of(feet), hand.slot == contracts::offhand_slot,
                   hand.player.hi, hand.player.lo);
        hand.finish(ctx);
    };
}
} // namespace circuit::gameplay::detail
