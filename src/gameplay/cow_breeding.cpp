// SPDX-License-Identifier: AGPL-3.0-only
#include "effect_commands.hpp"
#include "tread.hpp"
#include "criteria.hpp"
#include "reinforcements.hpp"
#include "woodland.hpp"
#include "bees.hpp"
#include "marine.hpp"
#include "companions.hpp"
#include "guardians.hpp"
#include "shell.hpp"
#include "team_rules.hpp"
#include "raiders.hpp"
#include "village_life.hpp"
#include "raid.hpp"
#include "splash.hpp"
#include "cart.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/player.hpp>
#include "catalyst.hpp"
#include <circuit/contracts/game_mode.hpp>
#include "animal_melee.hpp"
#include "armor_reply.hpp"
#include "arrow_target.hpp"
#include "animal_impact.hpp"
#include "creature_firework.hpp"
#include "creeper_hit.hpp"
#include "mount.hpp"
#include "warden_brain.hpp"
#include "trident_damage.hpp"
#include "animal_environment.hpp"
#include "creature_defense.hpp"
#include "cauldron_contact.hpp"
#include "entity_turn.hpp"
#include "animal_attacker.hpp"
#include "wither_rose.hpp"
#include "nether_mobs.hpp"
#include "animal_resistance.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include "splash_contact.hpp"
#include "endermite.hpp"
#include "fish_hit.hpp"
#include <circuit/gameplay/trident.hpp>
#include "hostile.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <numbers>
#include <circuit/gameplay/animal_bounds.hpp>
#include "cow_breeding.hpp"
#include "cow_navigation.hpp"
#include "cow_group.hpp"
#include "animal_internal.hpp"
#include "mob_reward.hpp"
#include "creature_fall.hpp"
#include <circuit/gameplay/attributes.hpp>
#include "farm_leisure.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include "zombie.hpp"
#include "zombie_combat.hpp"
#include "zombie_loot.hpp"
#include <memory>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace circuit::gameplay::animal {
namespace {
Dimensions body_size(const Entity& body, std::int32_t age) {
    auto size = *dimensions(*animal_species(body.kind), age);
    if (const auto scale = creature_size(body); scale != 1.f) {
        size.width *= scale;
        size.height *= scale;
    }
    return size;
}

double gravity(const Entity& body) noexcept {
    return body.animal().no_gravity ? 0. : body.attribute(contracts::AttributeKey::gravity, .08);
}


BreedCandidate pose(const Entity& e) {
    return {e.uuid, e.position, e.animal().timers, *animal_species(e.kind)};
}

bool eligible_record(const Entity& e, EntityKind kind = EntityKind::cow) {
    if (e.kind != kind || !animal_species(kind) || !e.matches_kind() || e.returns || !e.id.value ||
        e.uuid == entity::Uuid{} || !contracts::within_border(e.position)) return false;
    return e.animal().activity.origin == CowOrigin::stationary ? !entity_payload_fault(e) :
           valid_breeding_activity(e, e.animal(), e.animal_traits().floating);
}

bool pasture(BlockState state, std::string_view name) {
    if (!state.is(BlockType::other)) return false;
    const auto block = registry::block_of(state.registry_state());
    return block && registry::game_name(*block) == name;
}

// Recheck both cells at the bite. The plant at the feet takes precedence
// over the grass block below. Neither read can extend the loaded terrain.
void graze(RuleContext& ctx, const Entity& self, contracts::Vec3 start, CowUpdate& next, bool decide) {
    if (self.kind != EntityKind::sheep) return;
    auto& p = next.after;
    auto& remaining = p.timers.grazing;
    if (next.birth || self.animal().timers.in_love || p.activity.target != entity::Uuid{} ||
        p.food_follow.active || self.position != start ||
        start.y != std::floor(start.y) || start.y <= ctx.world().min_y ||
        !ctx.world().contains_position_y(start.y)) {
        remaining = 0;
        return;
    }
    if (remaining) {
        // Gameplay changes before the following observer update. The
        // destruction event and a paused age read identify the bite.
        if (--remaining != 5) return;
    } else if (!decide) return;
    const auto feet = contracts::block_of(start);
    const auto plant = ctx.block(feet);
    const bool short_grass = pasture(plant, "short_grass");
    // An actor with no displacement has no downward collision on its
    // first turn. Use the actual substrate, not the movement flag.
    const auto below = feet.relative(contracts::Direction::down);
    const auto soil = ctx.block(below);
    if (short_grass) {
        if (!pasture(soil, "grass_block") && !pasture(soil, "dirt")) return;
    } else if (!plant.is_air() || !pasture(soil, "grass_block")) return;
    const auto at = short_grass ? feet : below;
    const auto food = short_grass ? plant : soil;
    if (!remaining) {
        // Minecraft Wiki, Sheep / Behavior. The entity's own stream
        // supplies a repeatable trial on each eligible decision.
        auto random = LevelRandom::from_state(next.own_random);
        const auto roll = random.next_int(self.animal().timers.age < 0 ? 25 : 500);
        next.own_random = random.state();
        if (roll) return;
        // Only the opening turn can have another evaluation immediately
        // after it. That pair advances the first bite by one turn.
        const bool consecutive = self.animal().activity.next == BreedDecision::opening &&
                                 p.activity.next == BreedDecision::evaluate;
        remaining = consecutive ? 38 : 39;
        ctx.record(contracts::TraceKind::sheep_grazing, feet, self.id.value);
        return;
    }
    if (ctx.game_rule("mobGriefing")) {
        const auto dirt = registry::find_block(ctx.bundle().schema.content_release, "dirt").value();
        const auto replacement = short_grass ? blocks::air() : BlockState::registered(registry::block(dirt).default_state);
        ctx.record(contracts::TraceKind::level_event, at, 2001, food.raw());
        set_block(ctx, at, replacement);
    }
    p.sheared = false;
    if (p.timers.age < 0) p.timers.age = std::min(0, p.timers.age + 1200);
}

bool evaluate(CowActivity& brain, std::uint64_t slot) {
    // First turn since opening, then odd sums of local step and the
    // zero-based opening slot. Keep the next decision across WAL replay.
    const bool now = brain.next != CowDecision::skip;
    const bool next = brain.next == CowDecision::opening ? (slot & 1U) != 0 : !now;
    brain.next = next ? CowDecision::evaluate : CowDecision::skip;
    return now;
}

void reset_parents(AnimalPayload& owner, std::int32_t cooldown) {
    owner.timers.in_love = 0;
    owner.timers.grazing = 0;
    owner.timers.age = cooldown;
    owner.activity.cancel();
    owner.food_follow = {};
}

std::optional<std::uint8_t> mix_dyes(std::uint8_t a, std::uint8_t b, const GameData* data) {
    // The active recipe list is authoritative even for identical dyes.
    // Missing recipes and non-dye outputs both fall back to a parent.
    if (data) {
        const std::array<contracts::ItemStack, 2> slots{{
            {wool::dyes_by_color.at(a), 1}, {wool::dyes_by_color.at(b), 1}}};
        const auto mix = recipes::match(data->crafting, {2, 1, slots});
        return mix ? wool::dye_color(mix->result.item) : std::nullopt;
    }

    // Standalone simulations without a bound pack use the unordered
    // two-dye recipes observed with the defaults in both releases.
    struct Blend {
        std::uint8_t first, second, result;
    };
    static constexpr Blend blends[]{
        {0, 7, 8},   // white + gray = light gray
        {0, 11, 3},  // white + blue = light blue
        {0, 13, 5},  // white + green = lime
        {0, 14, 6},  // white + red = pink
        {0, 15, 7},  // white + black = gray
        {4, 14, 1},  // yellow + red = orange
        {6, 10, 2},  // pink + purple = magenta
        {11, 13, 9}, // blue + green = cyan
        {11, 14, 10} // blue + red = purple
    };
    for (const auto& blend : blends)
        if (blend.first == std::min(a, b) && blend.second == std::max(a, b)) return blend.result;

    return std::nullopt;
}

// Either parent can supply the value. Circuit reuses the saved
// initiator stream and consumes no draw for identical values.
template<class T>
T inherit(T a, T b, std::uint64_t& state) {
    if (a == b) return a;
    auto random = LevelRandom::from_state(state);
    const auto chosen = random.next_int(2) ? a : b;
    state = random.state();
    return chosen;
}

std::uint8_t offspring_color(std::uint8_t a, std::uint8_t b, std::uint64_t& state, const GameData* data) {
    if (const auto mixed = mix_dyes(a, b, data)) return *mixed;
    return inherit(a, b, state);
}

void calve(CowUpdate& result, const Entity& other, const Calving& event, const GameData* data) {
    auto& birth = result.birth.emplace();
    birth.partner = other.id;
    birth.partner_after = other.animal();
    birth.breeder = result.after.love_cause ? result.after.love_cause : birth.partner_after.love_cause;
    reset_parents(result.after, event.cooldown);
    reset_parents(birth.partner_after, event.cooldown);
    birth.calf.set_kind(other.kind);
    birth.calf.position = event.position;
    birth.calf.animal().timers = event.calf;
    birth.calf.animal().activity.origin = BreedOrigin::born;
    if (other.kind == EntityKind::sheep)
        birth.calf.animal().wool_color =
            offspring_color(result.after.wool_color, other.animal().wool_color, result.own_random, data);
    // Use a fresh timer, never a parent's remaining countdown. The draw
    // order relative to the orb and a due egg is Circuit's replay policy.
    if (other.kind == EntityKind::chicken)
        birth.calf.animal().timers.egg_lay_time = renew_egg_timer(result.own_random);
    if (other.kind != EntityKind::sheep)
        birth.calf.animal().variant = inherit(result.after.variant, other.animal().variant, result.own_random);
    if (!event.drop_experience) return;

    // One orb per observed isolated birth. Its value was 1..7. Choosing
    // a uniform draw from the initiator is a reproducible Circuit policy.
    auto random = LevelRandom::from_state(result.own_random);
    auto& orb = birth.orb.emplace(EntityKind::experience_orb);
    orb.position = event.position;
    orb.orb().experience = 1 + random.next_int(7);
    result.own_random = random.state();
}

std::expected<void, CowError>
finish_turn(CowUpdate& result, std::span<const Entity* const> others, const Pairing& outcome,
            const GameData* data) {
    auto& brain = result.after.activity;
    brain.cancel();
    if (const auto* pursuit = std::get_if<Courtship>(&outcome)) {
        brain.target = pursuit->target;
        brain.elapsed = pursuit->elapsed;
    } else if (const auto* event = std::get_if<Calving>(&outcome)) {
        const auto mate = std::ranges::find_if(others, [&](const auto* other) { return other->uuid == event->target; });
        if (mate == others.end()) return std::unexpected(CowError::unavailable);
        calve(result, **mate, *event, data);
    }
    // Only the initiator's timer runs here. The peer may have had its
    // turn already, or may count down from 6000 later in the same tick.
    auto timers = tick(result.after.timers);
    if (!timers && timers.error() == TimerError::egg_delay_required)
        timers = tick(result.after.timers, renew_egg_timer(result.own_random));
    if (!timers) return std::unexpected(CowError::invalid);
    result.after.timers = timers->timers;
    result.laid_egg = timers->laid_egg;
    return {};
}
} // namespace

std::uint8_t collar_color(std::uint8_t a, std::uint8_t b, std::uint64_t& state, const GameData* data) {
    return offspring_color(a, b, state, data);
}

bool valid_breeding_activity(const EntityHeader& e, const AnimalPayload& p, bool floating) noexcept {
    const auto& brain = p.activity;
    const auto species = animal_species(e.kind);
    if (!species || !contracts::valid_animal(*species, p.timers.egg_lay_time.has_value()) ||
        !e.seeded || e.own_random > LevelRandom::mask || p.timers.no_ai || p.timers.in_love < 0 ||
        (p.timers.age && p.timers.in_love) || !valid_velocity(e.velocity) ||
        !std::isfinite(e.fall_distance) || e.fall_distance < 0 || !contracts::finite(e.piston_push))
        return false;
    if (!p.valid_snow_contact(e.kind)) return false;
    if (p.wool_color && (e.kind != EntityKind::sheep || p.wool_color > 15)) return false;
    if (p.timers.grazing && (e.kind != EntityKind::sheep || p.timers.grazing > 39 ||
        brain.next == BreedDecision::opening || brain.target != entity::Uuid{} || p.food_follow.active ||
        p.injury.dead(e.kind))) return false;
    if (p.timers.arrow_fire > max_creature_fire) return false;
    if (!p.valid_variant(e.kind) || !p.injury.valid(e.kind)) return false;
    if (p.hatched && !brain.walking()) {
        if (brain.waypoint_code || !(std::abs(brain.yaw) <= 360)) return false;
    } else if (!brain.valid_steering(e.position)) return false;
    if (const auto f = p.food_follow; f.present()) {
        if (!brain.walking() || brain.target != entity::Uuid{} ||
            brain.next == BreedDecision::opening || p.injury.dead(e.kind) || f.cooldown > 99 ||
            (f.active && f.cooldown) || (!f.active && f.waypoint)) return false;
        if (f.waypoint && !brain.valid_waypoint(e.position, f.waypoint)) return false;
    }
    if (p.injury.active() && ((brain.origin != BreedOrigin::born && !brain.walking() && !p.fixed_wound()) ||
        (p.injury.dead(e.kind) && brain.target != entity::Uuid{}))) return false;
    switch (brain.origin) {
    case BreedOrigin::controlled:
        // Boats, carts and pistons still move it (own_kinds_stop_carts, push_slime_a).
        if (floating || !p.no_gravity || p.timers.age < 0) return false;
        break;
    case BreedOrigin::mobile:
    case BreedOrigin::walking_born:
    case BreedOrigin::wild_cow:
    case BreedOrigin::cage_cow:
    case BreedOrigin::egg_cow:
        if (e.kind != EntityKind::cow || p.no_gravity != floating ||
            (p.timers.age < 0 && brain.origin != BreedOrigin::walking_born)) return false;
        break;
    case BreedOrigin::walking_flock:
    case BreedOrigin::flock_born:
    case BreedOrigin::wild_flock:
    case BreedOrigin::cage_flock:
    case BreedOrigin::egg_flock:
        if (e.kind == EntityKind::cow || p.no_gravity != floating ||
            (p.timers.age < 0 && brain.origin != BreedOrigin::flock_born)) return false;
        break;
    case BreedOrigin::born:
        if (p.no_gravity != floating) return false;
        break;
    default: return false;
    }
    if (brain.next > BreedDecision::evaluate) return false;
    if (brain.target == entity::Uuid{}) return !brain.elapsed;
    return brain.target != e.uuid && brain.next != BreedDecision::opening && !p.timers.age && brain.elapsed <= 57;
}

bool valid_cow_activity(const EntityHeader& e, const AnimalPayload& p) noexcept {
    return e.kind == EntityKind::cow && valid_breeding_activity(e, p);
}

std::expected<CowUpdate, CowError>
plan_cow_turn(const Entity& self, std::span<const Entity* const> others, std::uint64_t slot, bool do_mob_loot) {
    if (self.kind != EntityKind::cow) return std::unexpected(CowError::invalid);
    return plan_breed_turn(self, others, slot, do_mob_loot);
}

std::expected<CowUpdate, CowError>
plan_breed_turn(const Entity& self, std::span<const Entity* const> others, std::uint64_t slot,
                bool do_mob_loot, const GameData* data) {
    if (!eligible_record(self, self.kind) || self.animal().activity.origin == BreedOrigin::stationary ||
        self.animal().activity.walking())
        return std::unexpected(CowError::invalid);
    CowUpdate result{self.animal(), self.own_random};
    auto& brain = result.after.activity;
    const bool decide = evaluate(brain, slot);
    std::optional<Courtship> prior;
    if (brain.target != entity::Uuid{}) prior = Courtship{brain.target, brain.elapsed};
    std::array<BreedCandidate, 2> local{};
    std::vector<BreedCandidate> herd;
    std::set<contracts::EntityId> ids;
    if (others.size() > local.size()) herd.resize(others.size());
    auto peers = herd.empty() ? std::span(local).first(others.size()) : std::span(herd);
    for (std::size_t i = 0; i < others.size(); ++i) {
        const auto* other = others[i];
        if (!other || !eligible_record(*other, self.kind)) return std::unexpected(CowError::invalid);
        const bool duplicate = herd.empty() ? (i && other->id == others.front()->id) : !ids.insert(other->id).second;
        if (other->id == self.id || duplicate)
            return std::unexpected(CowError::duplicate);
        peers[i] = pose(*other);
    }
    const auto outcome = pair_herd(pose(self), peers, prior, {decide, do_mob_loot});
    if (!outcome) {
        if (outcome.error() == PairingError::duplicate_identity) return std::unexpected(CowError::duplicate);
        return std::unexpected(CowError::unsupported);
    }
    const auto finished = finish_turn(result, others, *outcome, data);
    if (!finished) return std::unexpected(finished.error());
    return result;
}

namespace {
// These optional events are local to one turn. The state and its
// feedback must both survive the reservation check before publication.
struct ArrowTurn {
    struct Loss { float before{}, after{}; bool guarded{}; std::uint32_t source{}; };
    Loss void_hit, magic;
    float before_landing{};
    bool frightened{}; // by magic or withering
};

void apply_health(Entity& body, float remaining, float last) {
    // An accepted hit still replaces a restored display or a snowball
    // wound when Resistance prevents the entire health loss.
    if (remaining <= body.animal_health()) {
        body.animal().snow_contact.reset();
        body.animal().restored_hurt = 0;
    }
    if (remaining <= 0 && body.kind == EntityKind::pig && body.animal().pig.read().rider != contracts::PlayerKey{})
        detail::mounts::set_driver(body, {});
    if (!body.set_animal_health(std::max(0.f, remaining), last))
        throw std::logic_error("invalid animal health transition");
}

// Keep the live link until damage has passed all preflight checks.
// The copied victim has already discarded its driver by this point.
void unseat(RuleContext& ctx, Entity& active, const AnimalPayload& next) {
    if (active.kind == EntityKind::pig && next.injury.dead(active.kind) &&
        active.animal().pig.read().rider != contracts::PlayerKey{})
        detail::mounts::release(ctx, active);
}

void publish_animal_extra(Entity& out, const Entity& source) {
    if (out.animal_fractions() != source.animal_fractions() || out.animal_effects() != source.animal_effects()) {
        const bool ok = source.animal().injury.active()
            ? out.set_animal_extra(source.animal_fractions(), source.animal_effects())
            : out.set_splash_effects(source.animal_effects());
        if (!ok) throw std::logic_error("invalid animal health or effect transfer");
    }
    if (out.raised_health() != source.raised_health() && !out.set_raised_health(source.raised_health()))
        throw std::logic_error("invalid raised animal health");
    detail::remember_impact(out, source.animal_effect_profile().high_hit);
}

std::optional<float> saved_speed(const Entity& body) {
    if (body.saved_attributes().empty()) return {};
    return static_cast<float>(body.attribute(contracts::AttributeKey::movement_speed,
                                             ground_speed(*animal_species(body.kind))));
}

// Share the hidden-level
// rules and pulse cadence, without using player-specific health caps.
void advance_effects(Entity& body, ArrowTurn& turn) {
    if (body.animal_effects().empty()) return;
    auto list = body.animal_effects();
    auto& p = body.animal();
    auto& wound = p.injury;
    const auto limit = body.own_health(), most = body.maximum_health();
    for (auto it = list.begin(); it != list.end();) {
        const auto& top = it->levels.front();
        const auto time = top.duration == effects::infinite
            ? static_cast<std::int32_t>(body.tick_count % 0x7fffffff) : top.duration;
        if (!wound.dead(body.kind) && effects::acts(it->id, time, top.amplifier)) {
            // Above amplifier 3 either instant pulse already exceeds
            // twice the largest supported health pool.
            const auto scale = 1U << std::min(3, top.amplifier);
            const auto heal = it->id == 5 ? 4U * scale : it->id == 9 ? 1U : 0U;
            const float hp = body.animal_health();
            const auto harm = it->id == 6 ? 6.f * scale :
                (it->id == 19 || (it->id == 18 && hp > 1)) ? 1.f : 0.f;
            const float prior = wound.hurt_time ? detail::prior_impact(body) : 0.f;
            if (heal) {
                if (hp < most) apply_health(body, std::min(most, hp + heal), body.animal_last_hit());
            } else if (harm > prior && (prior || !wound.hurt_time)) {
                const auto source = it->id == 19 ? contracts::animal_arrow_event::wither :
                                    it->id == 6 ? contracts::animal_arrow_event::instant_damage : 0U;
                const auto window = p.snow_contact.value_or(wound.hurt_time);
                wound.landed = false;
                apply_health(body, hp - detail::animal_damage(body, harm - prior), std::min(limit, harm));
                turn.magic = {hp, body.animal_health(), window != 0, source};
                wound.hurt_time = window ? window : 10;
                detail::remember_impact(body, harm);
                // Withering ends its love, but not the way to a mate that it
                // is already on (nav_cost wither_rose, cows and pigs).
                if (it->id != 19 || p.injury.dead(body.kind)) p.activity.cancel();
                p.food_follow = {};
                p.timers.in_love = p.timers.grazing = 0;
                turn.frightened = true;
            }
        }
        if (effects::tick(*it).ended) it = list.erase(it);
        else ++it;
    }
    if (!body.set_splash_effects(std::move(list))) throw std::logic_error("invalid animal effect tick");
}

// Void hits are tested at the opening position. The cooldown counts down
// even outside the hazard. A dying body keeps moving for nineteen turns
// but neither ages nor takes part in mate selection during that time.
void advance_injury(Entity& body, bool exposed, ArrowTurn& turn) {
    auto& wound = body.animal().injury;
    if (wound.dead(body.kind)) {
        ++wound.death_time;
    } else if (exposed && !wound.hurt_time) {
        const float before = body.animal_health();
        const float hp = before - 4;
        wound.hurt_time = 10;
        if (hp <= 0) {
            wound.landed = false; // The lethal source is now the void.
            wound.death_time = 1;
        }
        // The wound of a body that keeps its feet records the hit itself.
        apply_health(body, hp, body.animal().fixed_profile() ? 4.f : hp <= 0 ? 0.f : body.animal_last_hit());
        turn.void_hit = {before, body.animal_health()};
    }
    // A landing later in this same turn can open a different window.
    if (wound.hurt_time && !--wound.hurt_time) detail::remember_impact(body, 0.f);
}

// The measured profile is a flat stone surface. This part advances
// momentum and collision, without choosing a wandering destination.
// AI-disabled victims keep their feet fixed. The older release damps
// Motion once per loaded turn, including during the death animation.
void move_fixed_victim(RuleContext& ctx, Entity& body) {
    auto& v = body.velocity;
    if (body.animal().timers.no_ai) {
        if (ctx.bundle().protocol == 769) {
            v.x *= 0.98;
            v.y *= 0.98;
            v.z *= 0.98;
        }
        if (body.animal_traits().held_motion && body.kind == EntityKind::chicken && !body.on_ground && v.y < 0)
            v.y *= 0.6;
        return;
    }
    // Zero walking speed does not suppress a pre-existing impulse.
    // Resolve the swept body without adding gravity or a fall distance.
    const auto trim = [](double n) { return std::abs(n) < 0.003 ? 0.0 : n; };
    v = {trim(v.x), trim(v.y), trim(v.z)};
    if (v == contracts::Vec3{}) return;
    const auto size = body_size(body, body.animal().timers.age);
    auto end = body.position;
    const auto movement = creature_displacement(body.contact.drag, v);
    const bool grounded = detail::move_entity(ctx, end, v, movement, size.width, size.height);
    if (!contracts::within_border(end) || !ctx.world().contains_position_y(end.y) ||
        !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(end)))) {
        v = {};
        return;
    }
    body.position = end;
    body.on_ground = grounded;
    v.x *= 0.91F;
    v.z *= 0.91F;
    v.y *= 0.98F;
}

void move_calf(RuleContext& ctx, Entity& body) {
    if (body.animal().activity.origin != CowOrigin::born) return;
    const auto start = body.position;
    const float drag = body.on_ground ? 0.91F * detail::slipperiness(ctx.block(
        contracts::block_of(body.position).relative(contracts::Direction::down))) : 0.91F;
    auto trim = [](double& v) { if (std::abs(v) < 0.003) v = 0; };
    trim(body.velocity.x);
    trim(body.velocity.y);
    trim(body.velocity.z);
    const auto size = body_size(body, body.animal().timers.age);
    contracts::Vec3 moved;
    const auto movement = creature_displacement(body.contact.drag, body.velocity);
    body.on_ground = detail::move_entity(ctx, body.position, body.velocity, movement, size.width, size.height, nullptr, &moved);
    if (body.on_ground) body.fall_distance = 0;
    else if (moved.y < 0) {
        body.fall_distance = longer_fall(body.fall_distance, static_cast<float>(-moved.y));
        if (ctx.bundle().rules->falls == contracts::FallDistance::before_landing)
            body.fall_distance = static_cast<float>(body.fall_distance);
    }
    body.velocity.x *= drag;
    body.velocity.z *= drag;
    body.velocity.y = (body.velocity.y - gravity(body)) * 0.98F;
    if (body.kind == EntityKind::chicken && !body.on_ground && body.velocity.y < 0) body.velocity.y *= 0.6;
    // Without a known column at its new place it stays where it was.
    if (contracts::within_border(body.position) && valid_animal_height(body, ctx.bundle(), ctx.world()) &&
        ctx.chunk_generation(contracts::chunk_of(contracts::block_of(body.position)))) return;
    body.position = start;
    body.velocity = {};
}

void spawn_family(RuleContext& ctx, const Birth& birth, EntityId parent) {
    const auto calf = ctx.spawn_entity(birth.calf);
    if (ctx.bundle().rules->id == contracts::portal_rules)
        ctx.record(TraceKind::animal_bred, contracts::block_of(birth.calf.position),
                   parent.value, calf.value, birth.partner.value);
    detail::record_spawn(ctx, calf, *ctx.peek_entity(calf));
    if (birth.breeder)
    {
        auto fact = detail::criteria::about("minecraft:bred_animals", birth.calf);
        detail::criteria::parents(fact, *ctx.peek_entity(parent), *ctx.peek_entity(birth.partner));
        ctx.credit(*birth.breeder, std::move(fact));
    }
    if (birth.orb) {
        const auto id = ctx.spawn_entity(*birth.orb);
        auto& orb = *ctx.entity(id);
        launch_orb(orb, ctx.bundle().rules->orbs);
        detail::record_spawn(ctx, id, orb);
    }
}

bool dry_surface(BlockState state) noexcept;

// Use the saved pre-turn distance. Movement resets the counter when
// it clips a downward step. Chickens coast without accumulating harm.
double land(RuleContext& ctx, Entity& body, contracts::Vec3 start, AnimalPayload& next) {
    const bool steered = body.kind == EntityKind::pig && body.on_ground && body.fall_distance > 0;
    if (steered) body.fall_distance = 0;
    if (!body.on_ground || body.kind == EntityKind::chicken || next.no_gravity ||
        next.injury.hurt_time || next.injury.dead(body.kind) || ctx.bundle().rules->id != contracts::portal_rules)
        return 0;
    const auto& prior = *ctx.peek_entity(body.id);
    if ((!steered && prior.on_ground) || !prior.fall_distance) return 0;
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    double distance = prior.fall_distance;
    if (last && start.y > body.position.y) distance += static_cast<float>(start.y - body.position.y);
    // Observed four-block impacts on the newer server retain a double
    // sum just below four, but still cost one point after rounding.
    const auto points = detail::creature_fall(
        ctx, body, distance, AnimalMotionEffects::read(body.animal_effects(), body.animal_effect_profile().detached).safe_fall_bonus());
    // survival/animal_falls: the block below only changes the damage, and
    // water on the floor takes it all.
    if (points <= 0 || detail::water_at(ctx, detail::entity_box(body)).inside) return 0;
    auto& wound = body.animal().injury;
    wound.hurt_time = 10;
    // Fixed profiles use the saved last-hit field for all direct
    // damage. Their checkpoint record has no independent landing flag.
    const auto raw = static_cast<float>(points);
    wound.landed = !next.fixed_profile();
    apply_health(body, body.animal_health() - detail::animal_damage(body, raw),
                 wound.landed ? 0.f : std::min(raw, static_cast<float>(AnimalInjury::maximum(body.kind))));
    next.injury = wound;
    next.snow_contact = body.animal().snow_contact;
    next.restored_hurt = body.animal().restored_hurt;
    if (wound.dead(body.kind)) {
        next.pig = body.animal().pig;
        next.activity.cancel();
        next.timers.grazing = 0;
        next.food_follow = {};
    }
    return distance;
}

// The particle burst samples the descent before clipping against the
// ground. This can yield dust without injury (chickens), and vice versa.
void landing_particles(RuleContext& ctx, const Entity& body) {
    if (!body.on_ground || body.animal().no_gravity || ctx.bundle().rules->id != contracts::portal_rules)
        return;
    const auto& prior = *ctx.peek_entity(body.id);
    if (prior.on_ground || prior.fall_distance <= 3 || body.position.y != std::floor(body.position.y)) return;
    const auto units = std::ceil(static_cast<float>(prior.fall_distance)) -
        (ctx.bundle().rules->falls == contracts::FallDistance::with_landing ? 1 : 0);
    if (!(units >= 4)) return;
    const auto feet = contracts::block_of(body.position);
    const auto support = ctx.block(feet.relative(contracts::Direction::down));
    if (!dry_surface(support)) return;
    // The observed count saturates at 375. This integer approximation
    // can differ by one particle on a long descent.
    const auto count = static_cast<std::uint32_t>(std::min(375.F, 10.F * units));
    ctx.record(TraceKind::animal_landing_particles, feet,
               contracts::double_bits(body.position.x), contracts::double_bits(body.position.z),
               (std::uint64_t{support.raw()} << 32) | count);
}

std::expected<void, CowError>
publish_turn(RuleContext& ctx, const Entity& self, contracts::Vec3 start, CowUpdate& next,
             const ArrowTurn& effects, double landing_distance, unsigned drops = 0) {
    const auto id = self.id;
    const unsigned family = next.birth ? (next.birth->orb ? 2U : 1U) : 0U;
    std::optional<detail::mob_loot::Reward> eggs;
    if (next.laid_egg) {
        eggs = detail::plan_eggs(ctx, self);
        if (!eggs) return std::unexpected(CowError::exhausted);
    }
    const unsigned count = family + (eggs ? static_cast<unsigned>(eggs->drops.stacks.size()) : 0u) + drops;
    if (count && (!ctx.final_ids() || !ctx.can_spawn_linked(count))) return std::unexpected(CowError::exhausted);
    landing_particles(ctx, self);
    const auto& prior = *ctx.peek_entity(id);
    double fallen = self.on_ground && !prior.on_ground ? prior.fall_distance : 0.;
    if (fallen > 0 && ctx.bundle().rules->falls == contracts::FallDistance::with_landing && start.y > self.position.y)
        fallen += static_cast<float>(start.y - self.position.y);
    if (landing_distance && self.kind == EntityKind::pig) {
        const auto seats = detail::mounts::passengers(*ctx.peek_entity(id));
        if (seats[0] != contracts::PlayerKey{}) {
            detail::mounts::fall(ctx, seats, landing_distance);
            if (ctx.peek_entity(id)->animal().pig.read().rider == contracts::PlayerKey{})
                next.after.pig.edit().rider = {};
        }
    }
    // Movement and linked-spawn preflight may decline the turn. Announce
    // committed contacts before any family or death drops in this root.
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        const auto& old = *ctx.peek_entity(id);
        // An effect can heal after a void hit or before a landing. Report
        // the health at each impact, independently of the final metadata.
        if (const auto& change = effects.void_hit; change.before)
            ctx.record(TraceKind::animal_void_hurt, contracts::block_of(start), id.value,
                       contracts::encode_animal_health(change.after), contracts::encode_animal_health(change.before));
        if (const auto& change = effects.magic; change.before) {
            detail::arrow_sound_origin(ctx, old, start, {1.f, change.before, change.after, change.guarded}, change.source);
            ctx.record(TraceKind::animal_magic_hurt, contracts::block_of(start), id.value,
                       contracts::encode_animal_health(change.after), contracts::encode_animal_health(change.before));
        }
        if (landing_distance)
            ctx.record(TraceKind::animal_fall_hurt, contracts::block_of(self.position), id.value,
                       detail::fall_health(self, self.animal_health()), contracts::encode_animal_health(effects.before_landing));
    }
    if (next.birth) {
        const auto& birth = *next.birth;
        // The serial root admits no other spawns between preflight and
        // these assignments. Refetch both parents after publishing births.
        spawn_family(ctx, birth, id);
        ctx.entity(birth.partner)->animal() = birth.partner_after;
    }
    if (eggs) detail::lay_eggs(ctx, self.position, next.own_random, *eggs);
    if (self.position != start) ctx.relocate_entity(id, self.position);
    auto& active = *ctx.entity(id);
    unseat(ctx, active, next.after);
    active.animal() = next.after;
    publish_animal_extra(active, self);
    active.own_random = next.own_random;
    active.velocity = self.velocity;
    active.on_ground = self.on_ground;
    active.fall_distance = self.fall_distance;
    active.last_tick = ctx.now();
    ++active.tick_count;
    if (fallen > 0) detail::tread::land(ctx, id, fallen);
    return {};
}

// Adult animals use a named pool for each species. The
// coat pool is resolved per victim before any inventory changes.
// The sequence keys are the big-endian halves of MD5(id).
struct AnimalLoot {
    std::string id;
    SequenceIdHash hash;
    struct Pool {
        std::uint16_t item;
        std::uint8_t minimum, maximum;
    };
    std::array<Pool, 2> pools;
};

const AnimalLoot& death_loot(EntityKind kind) {
    static const AnimalLoot chicken{"minecraft:entities/chicken", {0x56cf5f3d3f354bf1ULL, 0x4d6fddce00b4e498ULL},
                                    {{{items::feather, 0, 2}, {items::chicken, 1, 1}}}};
    static const AnimalLoot sheep{"minecraft:entities/sheep", {0x623ad1eb5dc6e89eULL, 0x0d12c68897c5aba8ULL},
                                  {{{items::mutton, 1, 2}, {items::white_wool, 1, 1}}}};
    static const AnimalLoot pig{"minecraft:entities/pig", {0x8cf80f9c53f2e152ULL, 0x125638e263910cdbULL},
                                {{{items::porkchop, 1, 3}, {}}}};
    static const AnimalLoot cow{"minecraft:entities/cow", {0xf18d816fdfeb04d1ULL, 0xd0edefc7dbb80042ULL},
                                {{{items::leather, 0, 2}, {items::beef, 1, 3}}}};
    switch (kind) {
    case EntityKind::chicken: return chicken;
    case EntityKind::sheep: return sheep;
    case EntityKind::pig: return pig;
    case EntityKind::cow: return cow;
    default: throw std::logic_error("unsupported animal drops");
    }
}

std::uint16_t cooked(std::uint16_t item) noexcept {
    switch (item) {
    case items::chicken: return items::cooked_chicken;
    case items::porkchop: return items::cooked_porkchop;
    case items::beef: return items::cooked_beef;
    case items::mutton: return items::cooked_mutton;
    default: return item;
    }
}

// In 1.21.4 the pig drops its saddle even with doMobLoot disabled.
// Equipment does not consume the species' named loot sequence.
bool saddle_drop(RuleContext& ctx, const Entity& body, bool credited) {
    if (body.kind != EntityKind::pig) return false;
    const auto& pig = body.animal().pig.read();
    if (pig.saddle.empty()) return false;
    if (ctx.bundle().protocol == 769) return true;
    return ctx.game_rule("doMobLoot") && (pig.drop > 1.f ||
        (credited && pig.drop > 0.f && detail::own_random(body).next_float() < pig.drop));
}

void drop_saddle(RuleContext& ctx, const Entity& body, contracts::Vec3 position, bool credited) {
    if (body.kind != EntityKind::pig || body.animal().pig.read().saddle.empty()) return;
    const auto stack = body.animal().pig.read().saddle;
    const bool drop = saddle_drop(ctx, body, credited);
    ctx.entity(body.id)->animal().pig.edit().saddle = {};
    if (drop) {
        auto random = detail::own_random(body);
        const auto dx = random.next_double() * .2 - .1;
        const auto dz = random.next_double() * .2 - .1;
        detail::spawn_dropped(ctx, contracts::block_of(position), position, {dx, .2, dz}, stack, 10);
    }
}

struct DeathDrops {
    RandomSequence sequence;
    // Two pools of at most 3 + 255 items, including command-created gear.
    std::array<contracts::ItemStack, 10> stacks{};
    unsigned count{};
    // What a pack's table gave instead of the pools.
    std::shared_ptr<detail::mob_loot::Rolled> replacement{};
    [[nodiscard]] unsigned size() const { return replacement ? static_cast<unsigned>(replacement->stacks.size()) : count; }
    [[nodiscard]] const contracts::ItemStack& at(unsigned i) const { return replacement ? replacement->stacks.at(i) : stacks.at(i); }
};

std::optional<DeathDrops> prepare_drops(RuleContext& ctx, const Entity& body, const AnimalPayload& victim,
                                        const detail::mob_loot::Kill& kill, detail::mob_loot::Cursors* cursors = nullptr) {
    const int looting = kill.looting;
    const bool smelt = kill.smelts;
    if (detail::mob_loot::uses_table(ctx, body.kind)) {
        DeathDrops drops{};
        auto local = LevelRandom::from_state(body.own_random);
        drops.replacement = std::make_shared<detail::mob_loot::Rolled>(detail::mob_loot::roll(
            ctx, body, kill, cursors, local));
        return drops;
    }
    const auto& table = death_loot(body.kind);
    const auto rolls = detail::mob_loot::preview(ctx, table.id, table.hash, cursors);
    if (!rolls) return {};
    DeathDrops drops{*rolls};
    for (const auto& pool : table.pools) {
        if (pool.item == items::white_wool && victim.sheared) continue;
        if (!pool.maximum) continue;
        int amount = pool.minimum == pool.maximum ? pool.minimum :
                     pool.minimum + drops.sequence.next_int(pool.maximum - pool.minimum + 1);
        if (looting > 0 && pool.item != items::white_wool)
            amount += static_cast<int>(looting * drops.sequence.next_float() + .5f);
        const auto item = pool.item == items::white_wool ? wool::items_by_color.at(victim.wool_color) :
                          (smelt || victim.timers.arrow_fire) ? cooked(pool.item) : pool.item;
        while (amount > 0) {
            const auto count = std::min(64, amount);
            drops.stacks.at(drops.count++) = {item, static_cast<std::uint8_t>(count)};
            amount -= count;
        }
    }
    if (cursors) cursors->insert_or_assign(table.id, drops.sequence);
    return drops;
}

void death_experience(RuleContext& ctx, const Entity& body, contracts::Vec3 feet, bool baby, bool rewarded,
                      const contracts::ItemStack* weapon) {
    const auto listener = detail::catalysts::nearest(ctx, feet);
    if (listener ? baby : !rewarded) {
        if (listener) detail::catalysts::bloom(ctx, *listener, feet, 0);
        return;
    }
    auto local = LevelRandom::from_state(body.own_random);
    const auto points = detail::mob_loot::experience(ctx, body.kind, 1 + ctx.random_int(3), weapon, local);
    if (listener) detail::catalysts::bloom(ctx, *listener, feet, points);
    else if (points) detail::award_experience(ctx, feet, points);
}

// The end of every death of an animal, after its drops.
void animal_experience(RuleContext& ctx, const Entity& body, contracts::Vec3 feet, bool baby, bool rewarded,
                       const contracts::ItemStack* weapon = nullptr) {
    const bool claimed = detail::roses::claimed(ctx, body);
    death_experience(ctx, body, feet, baby, rewarded, weapon);
    if (claimed) detail::roses::grow(ctx, feet);
}

void emit_drops(RuleContext& ctx, const Entity& body, contracts::Vec3 position, const DeathDrops& drops) {
    if (drops.replacement) detail::mob_loot::commit(ctx, *drops.replacement);
    else {
        const auto& table = death_loot(body.kind);
        ctx.random_sequence(table.id, table.hash) = drops.sequence;
    }
    // Observed launch ranges do not identify the seed. Use a local
    // reproducible stream, independent of the loot and level streams.
    auto launch = LevelRandom::from_state(body.own_random);
    for (unsigned i = 0; i < drops.size(); ++i) {
        Entity drop;
        drop.position = position;
        drop.item().stack = drops.at(i);
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        drop.velocity = {launch.next_double() * 0.2 - 0.1, 0.2, launch.next_double() * 0.2 - 0.1};
        detail::keep_random(drop, launch);
        detail::record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
}

std::expected<void, CowError>
commit_turn(RuleContext& ctx, Entity& body, contracts::Vec3 start, CowUpdate& next, ArrowTurn effects) {
    effects.before_landing = body.animal_health();
    const auto distance = land(ctx, body, start, next.after);
    const bool rewarded = next.after.player_credit != 0;
    if (next.after.injury.dead(body.kind)) next.after.player_credit = 0;
    // The instant of death differs by source. Check the opening record,
    // so a recovered fatal landing at death time zero cannot roll twice.
    if (!next.after.injury.dead(body.kind) || ctx.peek_entity(body.id)->animal().injury.dead(body.kind))
        return publish_turn(ctx, body, start, next, effects, distance);
    if (next.after.timers.age < 0 || !ctx.game_rule("doMobLoot")) {
        const bool baby = next.after.timers.age < 0;
        const auto at = next.after.injury.landed ? body.position : start;
        auto published = publish_turn(ctx, body, start, next, effects, distance, saddle_drop(ctx, body, rewarded));
        if (published) {
            drop_saddle(ctx, body, at, rewarded);
            animal_experience(ctx, body, at, baby, false);
        }
        return published;
    }

    const auto drops = prepare_drops(ctx, body, next.after, {.credited = rewarded});
    if (!drops) return std::unexpected(CowError::unsupported);
    const unsigned reserve = drops->size() + (rewarded ? 2 : 0) + saddle_drop(ctx, body, rewarded);
    if (auto result = publish_turn(ctx, body, start, next, effects, distance, reserve); !result) return result;
    const auto at = next.after.injury.landed ? body.position : start;
    emit_drops(ctx, body, at, *drops);
    drop_saddle(ctx, body, at, rewarded);
    animal_experience(ctx, body, at, false, rewarded);
    return {};
}

std::optional<contracts::BlockPos> saved_waypoint(contracts::Vec3 position, std::uint8_t code) {
    if (!code) return {};
    const auto p = contracts::block_of(position);
    const int index = code - 1;
    return contracts::BlockPos{p.x + index % 3 - 1, p.y, p.z + index / 3 - 1};
}

CowSteering stored_steering(const Entity& e) {
    const auto& a = e.animal().activity;
    return {e.uuid, a.target, e.last_tick, a.yaw, saved_waypoint(e.position, a.waypoint_code)};
}

bool remember_waypoint(std::uint8_t& code, const CowMotion& motion) {
    code = 0;
    if (!motion.waypoint) return true;
    const auto p = contracts::block_of(motion.position);
    const auto point = *motion.waypoint;
    const auto dx = point.x - p.x, dz = point.z - p.z;
    // The persisted horizontal waypoint describes a level step only.
    // Re-plan each airborne turn, including after checkpoint recovery.
    if (motion.position.y != p.y) return true;
    // Fast strides can finish beyond their waypoint. Keep the step
    // and pick a new adjacent node on the next turn.
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1) return motion.effects.speed != 0;
    code = static_cast<std::uint8_t>((dz + 1) * 3 + (dx + 1) + 1);
    return CowActivity::valid_waypoint(motion.position, code);
}

bool remember(CowActivity& brain, const CowMotion& motion) {
    brain.yaw = motion.yaw;
    return remember_waypoint(brain.waypoint_code, motion) && brain.valid_steering(motion.position);
}

void drift(RuleContext&, Entity&);
void coast_adult(RuleContext&, Entity&);
std::expected<CowSteering, CowError>
pursue(RuleContext&, Entity, std::uint64_t slot, contracts::Tick started, CowSteering, const ArrowTurn&);

std::expected<void, CowError>
advance_walking_adult(RuleContext&, Entity, std::uint64_t slot, contracts::Tick started, const ArrowTurn&);
} // namespace

namespace {
struct MeleeTarget {
    Entity body;
    contracts::AnimalStrike event;
    float amount{};
    std::uint8_t bane{};
    detail::Aim aim{}; // whom it hunted before the blow
    std::optional<DeathDrops> loot{};
    std::unique_ptr<detail::CreatureDrops> drops{};
    // The blow on a victim of the sweep, without the reductions.
    struct Sweep {
        float amount{};
        WeaponBonus bonus{};
    };
    std::optional<Sweep> sweep{};
};

using contracts::ErrorCode;

// Work on owned copies. In particular a failed secondary target, a
// missing UUID or exhausted sequence must not consume the primary hit.
contracts::Result<MeleeTarget> melee_target(const Entity& target, const PlayerInventory& attacker,
                                           float amount, std::uint64_t flags, const contracts::VersionBundle& bundle,
                                           contracts::Vec3 origin, const GameData* data,
                                           const WeaponBonus& bonus) {
    const bool modern = bundle.protocol >= 772;
    const auto& actor = *attacker.avatar;
    namespace hit = contracts::strike;
    auto body = target;
    const bool mite = body.kind == EntityKind::endermite;
    const bool zombie = body.undead_family();
    const bool unarmored = body.has_ground_body();
    const bool fish = body.fish_family();
    const auto hp = unarmored ? body.hostile_mob().health : zombie ? body.undead().health : mite ? body.endermite().health :
                    fish ? body.fish().health : body.animal_health();
    const bool young = equipped_kind(body.kind) ? young_equipped(body) :
                       body.kind == EntityKind::villager ? body.resident().age < 0 :
                       zombie ? body.zombie_family() && body.zombie().baby :
                       !mite && !fish && !unarmored && body.animal().timers.age < 0;
    const auto species = animal_species(body.kind).value_or(contracts::AnimalSpecies{});
    contracts::AnimalStrike event{body.id, species, young, hp, hp, flags, body.position, false};
    if (!body.saved_attributes().empty()) {
        const auto ground = ground_species(body.kind);
        event.raised = hp > (zombie || body.kind == EntityKind::creeper ? 20.f : body.slime_family() || ground == contracts::GroundSpecies{}
            ? body.own_health() : contracts::ground_max_health(ground));
    }
    if (body.kind == EntityKind::drowned) event.flags |= hit::drowned;
    if (body.kind == EntityKind::zombie_villager)
        event.flags |= hit::ground_flags(ground_species(body.kind), body.undead().silent);
    else if (zombie && body.undead().silent) event.flags |= hit::undead_silent;
    if (body.kind == EntityKind::zombified_piglin) event.flags |= hit::zombified_piglin;
    event.flags |= detail::undead_variant(body.kind) ? hit::variant_flags(body.kind == EntityKind::wither_skeleton) :
                   hit::skeleton_flags(skeleton_species(body.kind));
    if (body.slime_family())
        event.flags |= hit::slime_flags(body.mob().slime.size, body.kind == EntityKind::magma_cube, body.mob().silent);
    else if (body.uses_mob_payload()) event.flags |= hit::ground_flags(ground_species(body.kind), body.mob().silent);
    if (body.spider_family()) {
        event.flags |= hit::spider;
        if (body.kind == EntityKind::cave_spider) event.flags |= hit::cave_spider;
        if (body.spider().silent) event.flags |= hit::spider_silent;
    } else if (body.kind == EntityKind::creeper) {
        event.flags |= hit::creeper | hit::creeper_guard;
        if (body.creeper().silent) event.flags |= hit::creeper_silent;
    }
    if (fish) {
        event.flags |= hit::fish_flags(fish_species(body.kind));
        if (body.fish().silent) event.flags |= hit::fish_silent;
        if (body.fish().invulnerable && actor.game_mode != 1) return MeleeTarget{body, event, {}};
    }
    if (!std::isfinite(amount) || amount <= 0) return std::unexpected(ErrorCode::unsupported);
    const bool protected_hit = zombie ? body.undead().protected_hit() :
                               unarmored ? body.hostile_mob().protected_hit() :
                               mite ? body.endermite().hurt_time != 0 :
                               fish ? body.fish().hurt_time != 0 : body.animal().injury.hurt_time != 0;
    const float prior = !protected_hit || zombie || unarmored ? 0.f : fish ? body.fish().last_hit : detail::prior_impact(body);
    if (!zombie && !unarmored && protected_hit && ((!prior && !mite && !fish) || amount <= prior))
        return MeleeTarget{body, event, {}};
    bool fresh = !protected_hit;
    const auto armor = [&] {
        return detail::melee_defense(data, body, bonus.armor_adjustment, flags & hit::mob_smash, bonus.reflected);
    };
    if (zombie) {
        if (!detail::wound_zombie(body, amount, true, true, actor.game_mode == 1, false, armor()))
            return MeleeTarget{body, event, {}};
        event.after = body.undead().health;
    } else if (unarmored) {
        if (protected_helper(body, attacker.player)) return MeleeTarget{body, event, {}};
        if (!detail::wound_hostile_mob(body, amount, true, actor.game_mode == 1, true, false, false,
                                       armor())) return MeleeTarget{body, event, {}};
        event.after = body.hostile_mob().health;
    } else if (fish) {
        auto& f = body.fish();
        f.health = event.after = std::max(0.f, hp - detail::animal_damage(body, amount - prior));
        if (!f.health) f.activity = {};
        f.player_credit = f.health ? player_credit_ticks : 0;
        f.last_hit = amount;
        f.restored_hurt = 0;
        if (fresh) f.hurt_time = 10;
    } else if (mite) {
        auto& m = body.endermite();
        const auto impact = std::min(amount, 8.f);
        m.health = event.after = std::max(0.f, hp - detail::animal_damage(body, amount - prior));
        m.player_credit = m.health ? player_credit_ticks : 0;
        if (fresh) detail::begin_endermite_hurt(m);
        if (!m.health) m.activity = {.arrow_fire = m.activity.arrow_fire};
        detail::note_hostile_hit(m.activity, impact);
    } else {
        auto& animal = body.animal();
        auto& injury = animal.injury;
        if (animal.snow_contact) injury.hurt_time = *animal.snow_contact;
        fresh = !injury.hurt_time;
        const auto impact = std::min(amount, static_cast<float>(AnimalInjury::maximum(body.kind)));
        injury.landed = false;
        apply_health(body, hp - detail::animal_damage(body, amount - prior), impact);
        if (fresh) injury.hurt_time = 10;
        event.after = body.animal_health();
        animal.player_credit = event.after ? player_credit_ticks : 0;
        animal.activity.cancel();
        animal.food_follow = {};
        animal.timers.in_love = 0;
        animal.timers.grazing = 0;
        detail::leisure::frighten(bundle, animal);
    }
    event.flags |= hit::hit;
    if (detail::resisted(target, event.before, event.after)) event.flags |= hit::resisted;
    event.flags |= static_cast<std::uint64_t>(damage::damage_indicators(event.before - event.after)) << 32;
    if (!event.after) event.flags |= hit::killed;
    const auto yaw = actor.yaw * std::numbers::pi / 180;
    const double scale = 1. - detail::push_resistance(body);
    const auto push = [&](double force, double x, double z) {
        const auto v = body.velocity;
        const auto next = damage::knock({v.x, v.y, v.z}, force * scale, x, z, body.on_ground);
        body.velocity = {next.x, next.y, next.z};
    };
    if ((flags & hit::secondary) && !modern) push(0.4f, -std::sin(yaw), std::cos(yaw));
    if (fresh) {
        event.flags |= hit::fresh;
        push(0.4f, body.position.x - origin.x, body.position.z - origin.z);
    }
    if ((flags & hit::secondary) && modern) push(0.4f, -std::sin(yaw), std::cos(yaw));
    if (event.after && bonus.ignite > 0 && !immune_to_fire(body.kind)) {
        note_ignition(body);
        const auto ticks = std::min<int>(max_creature_fire, damage::ignite(0, bonus.ignite, 1.));
        if (fish) body.fish().fire = std::max<int>(body.fish().fire, ticks);
        else {
            auto& fire = zombie ? body.undead().activity.arrow_fire :
                         unarmored ? body.hostile_mob().activity.arrow_fire :
                         mite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire;
            fire = std::max<int>(fire, ticks);
        }
    }
    const float force = bonus.knockback + ((flags & hit::sprint) ? 1.f : 0.f);
    if (!(flags & hit::secondary) && force > 0.f) {
        push(0.5 * force, -std::sin(yaw), std::cos(yaw));
        event.flags |= hit::knockback;
    }
    if (!zombie && !fish && !unarmored) detail::remember_impact(body, amount);
    detail::remember_attacker(body, attacker.player, bundle);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return std::unexpected(ErrorCode::unsupported);
    return MeleeTarget{body, event, amount, bonus.bane, detail::aim_of(target)};
}

struct MeleeGroup {
    std::vector<MeleeTarget> victims;
    bool applied{}, drops{}, reflected{};
};

contracts::Result<MeleeGroup> prepare_group(RuleContext& ctx, const PlayerInventory& attacker, const Entity* target,
                                             const physics::Aabb& area, Melee blow) {
    namespace hit = contracts::strike;
    const auto& actor = *attacker.avatar;
    std::vector<MeleeTarget> victims;
    if (target) {
        auto first = melee_target(*target, attacker, blow.amount, blow.flags, ctx.bundle(),
                                  blow.origin.value_or(actor.position), ctx.data(), blow.bonus);
        if (!first) return std::unexpected(first.error());
        victims.push_back(std::move(*first));
    }
    const bool applied = !target || (victims.front().event.flags & hit::hit);
    if (applied && (blow.flags & hit::sweep)) {
        for (const auto id : detail::entities_intersecting(ctx, area)) {
            if (target && id == target->id) continue;
            const auto* other = ctx.peek_entity(id);
            if (!other || other->kind == EntityKind::armor_stand ||
                !melee_candidate(*other, ctx.bundle(), ctx.dimension())) continue;
            if (team_rules::allied(ctx, attacker.player, other->uuid)) continue;
            const auto dx = other->position.x - actor.position.x, dy = other->position.y - actor.position.y;
            const auto dz = other->position.z - actor.position.z;
            if (dx * dx + dy * dy + dz * dz >= 9) continue;
            // The main victim can be a different species. Test the enchantments
            // again for each secondary while the attacking equipment is intact.
            const auto bonus = melee_bonus(ctx.data(), attacker, entity_kind_name(other->kind));
            const auto amount = damage::sweep_damage(blow.charged, blow.sweep_ratio, bonus.extra, blow.charge);
            auto next = melee_target(*other, attacker, amount, hit::secondary, ctx.bundle(), actor.position,
                                     ctx.data(), bonus);
            if (!next) return std::unexpected(next.error());
            next->sweep = MeleeTarget::Sweep{amount, bonus};
            victims.push_back(std::move(*next));
        }
    }
    unsigned reserve = 0;
    const bool drops = ctx.game_rule("doMobLoot");
    for (const auto& v : victims) if (v.event.flags & hit::killed) reserve += saddle_drop(ctx, v.body, true);
    if (drops) {
        // A pack can name a standalone pool's sequence too.
        // Only this local preview advances until all births are feasible.
        detail::mob_loot::Cursors cursors;
        for (auto& v : victims) {
            if (!(v.event.flags & hit::killed)) continue;
            if (v.body.undead_family() || v.body.fish_family() || v.body.has_ground_body()) {
                // One sweep can alternate species. Each table advances
                // independently, in target order, even during preflight.
                auto loot = detail::preview_weapon_drops(ctx, v.body, true, &cursors, false,
                    blow.bonus.reflected ? nullptr : &attacker.slots[contracts::hotbar_first + actor.held], true);
                if (!loot) return std::unexpected(ErrorCode::not_usable);
                v.drops = std::make_unique<detail::CreatureDrops>(std::move(*loot));
                reserve += v.drops->reserve();
                continue;
            }
            if (v.event.baby) continue;
            if (v.body.kind == EntityKind::endermite) {
                ++reserve; // One three-point orb, with no item rolls.
                continue;
            }
            const auto& weapon = attacker.slots[contracts::hotbar_first + actor.held];
            const auto* data = ctx.data();
            int looting{};
            bool smelt{};
            if (!blow.bonus.reflected && !weapon.empty() && data && data->enchantment_level) {
                if (data->looting)
                    looting = static_cast<int>(std::clamp(data->enchantment_level(weapon, *data->looting), 0L, 255L));
                smelt = std::ranges::any_of(data->smelts_loot, [&](auto id) {
                    return data->enchantment_level(weapon, id) > 0;
                });
            }
            const auto* used = blow.bonus.reflected ? nullptr : &weapon;
            v.loot = prepare_drops(ctx, v.body, v.body.animal(),
                                   {.credited = true, .weapon = used, .looting = looting, .smelts = smelt, .direct = used != nullptr}, &cursors);
            if (!v.loot) return std::unexpected(ErrorCode::not_usable);
            // One to three XP can require two one-point orbs. A merge
            // with an existing orb can only lower the reservation.
            reserve += v.loot->size() + detail::mob_loot::animal_orbs(ctx, v.body.kind, used);
        }
    } else {
        for (auto& v : victims) if ((v.event.flags & hit::killed) && equipped_kind(v.body.kind)) {
            auto held = detail::equipment_drops(v.body, {}, false, false, ctx.bundle().protocol == 769);
            reserve += held.reserve();
            v.drops = std::make_unique<detail::CreatureDrops>(std::move(held));
        }
    }
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve)))
        return std::unexpected(ErrorCode::not_usable);

    return MeleeGroup{std::move(victims), applied, drops, blow.bonus.reflected};
}

// An earlier victim can change a later one after the preflight: its death
// clears a seat, starts gossip and wakes the anger of its kind. Resolve the
// same blow on the body as it is now, so that the prepared copy does not undo
// that. The preflight reserved drops for its own outcome, so only an equal
// outcome is applied.
bool renew(RuleContext& ctx, const PlayerInventory& attacker, MeleeTarget& v) {
    if (!v.sweep) return true;
    const auto* live = ctx.peek_entity(v.event.target);
    if (!live) return false;
    auto next = melee_target(*live, attacker, v.sweep->amount, contracts::strike::secondary, ctx.bundle(),
                             attacker.avatar->position, ctx.data(), v.sweep->bonus);
    if (!next || next->event.flags != v.event.flags || next->event.after != v.event.after) return false;
    v.body = std::move(next->body);
    v.event = next->event;
    return true;
}

void commit_group(RuleContext& ctx, const PlayerInventory& attacker, std::uint64_t admission, MeleeGroup& group) {
    namespace hit = contracts::strike;
    const auto& actor = *attacker.avatar;
    auto& victims = group.victims;
    const bool drops = group.drops;
    for (auto& v : victims) {
        if (!renew(ctx, attacker, v)) {
            v.event.flags = 0;
            continue;
        }
        const auto& e = v.event;
        const bool mite = v.body.kind == EntityKind::endermite;
        const bool zombie = v.body.undead_family();
        if (e.flags & hit::hit) {
            auto& active = *ctx.entity(e.target);
            if (!e.after) detail::raids::credit(ctx, active, attacker.player);
            if (zombie) {
                detail::apply_undead_wound(active, v.body);
                if (e.after && !active.undead().no_ai && survival_like(actor.game_mode))
                    detail::provoke_undead(active, attacker.player);
            } else if (v.body.uses_mob_payload()) {
                active.mob() = v.body.mob();
                const bool provoke = ctx.difficulty() && survival_like(actor.game_mode);
                const bool resident = active.kind == EntityKind::villager;
                detail::ground_reaction(active, provoke || resident ? attacker.player : contracts::PlayerKey{}, true);
                if (detail::mounts::rideable(active.kind)) detail::mounts::sync(ctx, active);
                if (resident && !e.after) detail::village::witnesses(ctx, active, attacker.player);
                if (provoke && detail::nether::pig(active.kind))
                    detail::nether::alarm(ctx, attacker.player, active.position, true, active.id);
            } else if (v.body.has_ground_body()) {
                active.hostile_mob() = v.body.hostile_mob();
                if (e.after && !active.hostile_mob().no_ai && survival_like(actor.game_mode)) {
                    auto& ai = active.hostile_mob().activity;
                    ai.target = attacker.player;
                    ai.victim = {};
                    ai.unseen = ai.search_delay = ai.waypoint = 0;
                }
            } else if (v.body.fish_family()) {
                active.fish() = v.body.fish();
            } else if (mite) {
                active.endermite() = v.body.endermite();
                detail::remember_impact(active, v.body.animal_effect_profile().high_hit);
                if (e.after && !active.endermite().traits.no_ai && survival_like(actor.game_mode)) {
                    auto& a = active.endermite().activity;
                    a.target = attacker.player;
                    a.victim = {};
                    a.unseen = a.search_delay = a.waypoint = 0;
                }
            } else {
                unseat(ctx, active, v.body.animal());
                active.animal() = v.body.animal();
                publish_animal_extra(active, v.body);
            }
            if (e.after) {
                if (active.kind == EntityKind::wolf && survival_like(actor.game_mode))
                    detail::pets::warn(ctx, active, attacker.player);
                if (active.kind == EntityKind::bee) detail::bees::alarm(ctx, active.position, attacker.player, true);
                if (detail::woodland::family(active.kind)) detail::woodland::upset(ctx,active,attacker.player,true);
                detail::pets::assist(ctx, active, attacker.player);
            }
            if (e.after && (active.village_family() || active.kind == EntityKind::cat ||
                            active.kind == EntityKind::breeze || active.kind == EntityKind::witch) &&
                (zombie ? active.undead().activity.arrow_fire : active.hostile_mob().activity.arrow_fire))
                note_ignition(active);
            if (v.bane && e.after) {
                // Each surviving arthropod rolls its own duration even when
                // caught by a sweep. Other victims leave their stream untouched.
                auto random = detail::own_random(active);
                const auto duration = 30 + static_cast<std::int32_t>(
                    std::round(random.next_float() * (10 * (v.bane - 1))));
                detail::keep_random(active, random);
                LivingState life;
                life.effects = active.animal_effects();
                if (living::give(life, 1, {3, duration}) && !active.set_splash_effects(std::move(life.effects)))
                    throw std::logic_error("invalid Bane slowness");
            }
            if (!zombie) detail::assign_attacker(active, v.body.animal_attacker());
            active.velocity = v.body.velocity;
            if (e.after && active.kind == EntityKind::shulker)
                detail::shell::hurt(ctx, active.id, false);
        }
        const auto cell = contracts::block_of(e.feet);
        if (e.flags & hit::hit) {
            const auto amount = v.amount;
            if (ctx.bundle().rules->id == contracts::portal_rules) {
                auto& owner = ctx.player(attacker.player);
                if (!group.reflected && !(e.flags & hit::secondary))
                    statistics::award(ctx, owner, "minecraft:damage_dealt", living::damage_units(e.before - e.after));
                if (e.before > 0 && !e.after) statistics::defeat(ctx, owner, entity_kind_name(v.body.kind), v.body.uuid.text());
            }
            const auto victim = detail::criteria::describe(v.body);
            ctx.attack_credit(attacker.player,
                {.trigger = "minecraft:player_hurt_entity", .type = victim.type, .at = cell,
                 .target = e.feet, .baby = victim.baby, .variant = victim.variant, .direct = "minecraft:player",
                 .damage = group.reflected ? "minecraft:thorns" : e.flags & hit::mob_smash ? "minecraft:mace_smash" : "minecraft:player_attack",
                 .dealt = amount, .taken = e.before - e.after,
                 .weapon = attacker.slots[contracts::hotbar_first + actor.held], .gear = victim.gear}, e.after == 0);
        }
        ctx.record(group.reflected ? TraceKind::player_thorns : TraceKind::player_attack,
                   contracts::block_of(actor.position), attacker.player.hi, attacker.player.lo, admission);
        ctx.record(equipped_kind(v.body.kind) ? contracts::strike::equipment_hit(ground_species(v.body.kind)) :
                   v.body.kind == EntityKind::villager ? TraceKind::villager_hurt :
                   v.body.kind == EntityKind::zombie_villager ? TraceKind::zombie_villager_hurt :
                   detail::undead_variant(v.body.kind) ? TraceKind::undead_variant_hurt :
                   zombie || v.body.kind == EntityKind::creeper ? TraceKind::hostile_hurt :
                   v.body.slime_family() ? TraceKind::slime_hurt :
                   v.body.kind == EntityKind::blaze ? TraceKind::blaze_hurt :
                   v.body.kind == EntityKind::ghast ? TraceKind::ghast_hurt :
                   v.body.kind == EntityKind::witch ? TraceKind::witch_hurt :
                   v.body.kind == EntityKind::breeze ? TraceKind::breeze_hurt :
                   v.body.kind == EntityKind::cat ? TraceKind::cat_hurt :
                   v.body.kind == EntityKind::warden ? TraceKind::warden_hurt :
                   v.body.kind == EntityKind::enderman ? TraceKind::enderman_hurt :
                   v.body.kind == EntityKind::silverfish ? TraceKind::silverfish_hurt :
                   v.body.kind == EntityKind::iron_golem ? TraceKind::iron_golem_hurt :
                   v.body.spider_family() ? TraceKind::spider_hurt :
                   mite ? TraceKind::endermite_hurt :
                   v.body.fish_family() ? TraceKind::fish_hurt : TraceKind::animal_strike,
                   cell, e.target.value, e.health_bits(),
                   e.result_bits() | (detail::submerged_drowned(ctx, v.body) ? hit::submerged : 0));
        ctx.record(TraceKind::animal_strike_sound, cell, contracts::double_bits(e.feet.x),
                   contracts::double_bits(e.feet.y), contracts::double_bits(e.feet.z));
        if (e.flags & hit::hit) {
            // Preserve the actual impulse before this animal's own turn
            // moves the feet or damps its velocity.
            const auto speed = v.body.velocity;
            ctx.record(TraceKind::animal_strike_motion, cell, contracts::double_bits(speed.x),
                       contracts::double_bits(speed.y), contracts::double_bits(speed.z));
        }
        if (!(e.flags & hit::killed)) continue;
        if (zombie || v.body.fish_family() || v.body.has_ground_body()) {
            detail::finish_creature_death(ctx, v.body, e.feet, v.drops.get());
        } else if (mite) {
            if (!detail::catalysts::absorb(ctx, e.feet, 3) && drops) detail::award_experience(ctx, e.feet, 3);
        } else {
            if (v.loot) emit_drops(ctx, v.body, e.feet, *v.loot);
            drop_saddle(ctx, v.body, e.feet, true);
            animal_experience(ctx, v.body, e.feet, e.baby, bool(v.loot), group.reflected ? nullptr :
                              &attacker.slots[contracts::hotbar_first + actor.held]);
        }
    }
    if (group.reflected) return; // thorns never cause further post-attack effects
    // Keep the strike and its drop records contiguous. The retaliation
    // can consume a totem or remove a player, so finish the sweep first.
    const auto player = attacker.player;
    for (const auto& v : victims) {
        if (!(v.event.flags & hit::hit)) continue;
        if (v.body.zombie_family()) detail::call_reinforcements(ctx, v.body.id, true, v.aim, survival_like(actor.game_mode) ? player : contracts::PlayerKey{});
        if (detail::guardians::aquatic(v.body.kind)) detail::guardians::retaliate(ctx, v.body, player);
        detail::armor_reply::on_melee(ctx, v.body, player, v.event.flags & hit::mob_smash);
        if (const auto* inv = ctx.peek_player(player); inv && inv->avatar)
            detail::effect_commands::after_attack(ctx, detail::effect_commands::Actor{*inv}, detail::effect_commands::Actor{v.body},
                                                  v.event.flags & hit::mob_smash ? "minecraft:mace_smash" : "minecraft:player_attack");
    }
}
} // namespace

contracts::Result<bool> strike_animals(RuleContext& ctx, const PlayerInventory& attacker, const Entity& target,
                                       std::uint64_t admission, Melee blow) {
    auto group = prepare_group(ctx, attacker, &target, detail::entity_box(target).inflate(1, .25, 1), blow);
    if (!group) return std::unexpected(group.error());
    commit_group(ctx, attacker, admission, *group);
    return group->applied;
}

contracts::Result<SweepCommit> sweep_mobs(RuleContext& ctx, const PlayerInventory& attacker,
                                           const physics::Aabb& area, std::uint64_t admission, Melee blow) {
    auto group = prepare_group(ctx, attacker, nullptr, area, blow);
    if (!group) return std::unexpected(group.error());
    if (group->victims.empty()) return SweepCommit{};
    return SweepCommit{[&ctx, &attacker, admission, hits = std::move(*group)]() mutable {
        commit_group(ctx, attacker, admission, hits);
    }};
}

bool accepts_arrow(const Entity& e) noexcept {
    if (e.has_ground_body())
        return e.matches_kind() && !e.returns && e.seeded && e.hostile_mob().health > 0;
    if (e.fish_family())
        return e.matches_kind() && !e.returns && e.seeded && e.fish().health > 0;
    if (e.undead_family())
        return e.matches_kind() && !e.returns && e.seeded && e.undead().health > 0;
    if (e.kind == EntityKind::endermite)
        return e.matches_kind() && !e.returns && e.seeded && e.endermite().health > 0;
    if (!animal_species(e.kind) || e.returns || !e.matches_kind()) return false;
    return !e.animal().injury.dead(e.kind);
}

// A fresh contact sets a real protection window with no loss of health.
// Later projectiles still burst, including those stopped by this window.
namespace {
bool zero_contact(RuleContext& ctx, const Entity& projectile, const Entity& target,
                  contracts::PlayerKey owner, contracts::Vec3 impact) {
    if (target.has_ground_body())
        return detail::hit_hostile_mob(ctx, target, projectile, owner, impact, 0);
    if (target.undead_family())
        return detail::hit_zombie(ctx, target, projectile, owner, impact, 0);
    if (target.kind == EntityKind::endermite)
        return detail::hit_endermite(ctx, target, projectile, owner, impact, 0);
    if (target.fish_family())
        return detail::hit_fish(ctx, target, projectile, owner, impact, 0);
    auto body = target;
    auto& p = body.animal();
    if (p.injury.hurt_time || p.snow_contact.value_or(0)) return false;
    const auto direction = detail::impact_direction(projectile, body, true);
    const auto& v = body.velocity;
    const auto force = damage::knock({v.x, v.y, v.z}, 0.4f, direction.x, direction.z, body.on_ground);
    body.velocity = {force.x, force.y, force.z};
    p.snow_contact = 10;
    p.restored_hurt = 0;
    if (owner != contracts::PlayerKey{} && ctx.presence_of(owner)) {
        p.player_credit = player_credit_ticks;
        detail::remember_attacker(body, owner, ctx.bundle());
    }
    p.activity.cancel();
    p.food_follow = {};
    p.timers.in_love = 0;
    p.timers.grazing = 0;
    detail::leisure::frighten(ctx.bundle(), p);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return false;
    const auto id = body.id;
    auto& live = *ctx.entity(id);
    live.animal() = p;
    detail::assign_attacker(live, body.animal_attacker());
    live.velocity = body.velocity;
    live.own_random = body.own_random;
    const auto health = contracts::encode_animal_health(body.animal_health());
    detail::arrow_sound_origin(ctx, body, body.position, {0.f, body.animal_health(), body.animal_health()});
    detail::record_indirect_source(ctx, projectile, impact, owner);
    ctx.record(projectile.kind == EntityKind::firework_rocket ? TraceKind::animal_arrow_hurt : TraceKind::animal_snowball_hit,
               contracts::block_of(body.position), id.value, health, health);
    return true;
}

// Positive projectile hits share the protected damage window, knockback
// and loot preflight. Only arrows carry fire, punch or ammunition.
bool apply_projectile(RuleContext& ctx, const Entity& projectile, EntityId id, contracts::Vec3 impact,
                    float damage, contracts::PlayerKey owner, const PlayerArrow* shot, detail::BlastImpact blast = {}) {
    const auto* victim = ctx.peek_entity(id);
    if (!victim || !accepts_arrow(*victim) || !ctx.bundle().rules || ctx.bundle().rules->id != contracts::portal_rules ||
        (victim->has_breeding_activity() &&
         !breeding_host(victim->kind, victim->animal().activity.origin, ctx.dimension())))
        return false;
    if (!damage && projectile.kind == EntityKind::firework_rocket)
        return zero_contact(ctx, projectile, *victim, owner, impact);
    if (!(damage > 0) || !std::isfinite(damage)) return false;
    if (victim->has_ground_body())
        return detail::hit_hostile_mob(ctx, *victim, projectile, owner, impact, damage, blast);
    if (victim->undead_family())
        return detail::hit_zombie(ctx, *victim, projectile, owner, impact, damage, blast);
    if (victim->kind == EntityKind::endermite)
        return detail::hit_endermite(ctx, *victim, projectile, owner, impact, damage, blast);
    if (victim->fish_family())
        return detail::hit_fish(ctx, *victim, projectile, owner, impact, damage, blast);
    auto body = *victim;
    auto& p = body.animal();
    auto& wound = p.injury;
    const float limit = static_cast<float>(AnimalInjury::maximum(body.kind));
    const auto before = body.animal_health();
    // A stronger second arrow adds only the difference during the
    // original window. It starts neither a new countdown nor a new push.
    const float prior = wound.hurt_time ? detail::prior_impact(body) : 0.f;
    if (wound.hurt_time && (!prior || damage <= prior)) return false;
    // A stronger hit takes over the remaining window. A snowball
    // represents zero prior loss, even when an older wound is present.
    if (p.snow_contact) wound.hurt_time = *p.snow_contact;
    const bool protected_hit = wound.hurt_time != 0;
    wound.landed = false;
    apply_health(body, before - detail::animal_damage(body, damage - prior),
                 std::min(damage, limit));
    if (projectile.kind == EntityKind::small_fireball && p.timers.arrow_fire < 100)
        p.timers.arrow_fire = 100;
    if (shot) {
        if (projectile.arrow().fire > 0 && p.timers.arrow_fire < 100) p.timers.arrow_fire = 100;
        if (!wound.dead(body.kind)) detail::apply_arrow_effects(ctx, body, projectile);
    }
    const auto v = detail::impact_direction(projectile, body, !protected_hit);
    const auto horizontal = std::hypot(v.x, v.z);
    if (!protected_hit) {
        wound.hurt_time = 10;
    }
    if (!protected_hit && !blast.radial && projectile.kind != EntityKind::creeper && projectile.kind != EntityKind::end_crystal &&
        !detail::stray_skull(ctx, projectile, blast)) {
        const auto push = damage::knock({body.velocity.x, body.velocity.y, body.velocity.z},
                                         0.4f, v.x, v.z, body.on_ground);
        body.velocity = {push.x, push.y, push.z};
    }
    if (shot && shot->punch && horizontal >= 1e-4) {
        const auto extra = 0.6 * shot->punch / horizontal;
        body.velocity.x += v.x * extra;
        body.velocity.z += v.z * extra;
        body.velocity.y += 0.1;
    }
    if (!valid_velocity(body.velocity)) return false;

    p.activity.cancel();
    p.food_follow = {};
    p.timers.in_love = 0;
    p.timers.grazing = 0;
    detail::leisure::frighten(ctx.bundle(), p);
    const bool present = owner != contracts::PlayerKey{} && ctx.presence_of(owner).has_value();
    if (present) p.player_credit = player_credit_ticks;
    const bool rewarded = p.player_credit != 0;
    if (wound.dead(body.kind)) p.player_credit = 0;
    detail::remember_impact(body, damage);
    if (present) detail::remember_attacker(body, owner, ctx.bundle());
    if (entity_payload_fault(body)) return false;
    std::optional<DeathDrops> drops;
    if (wound.dead(body.kind) && p.timers.age >= 0 && ctx.game_rule("doMobLoot")) {
        drops = prepare_drops(ctx, body, p, {.credited = rewarded});
        if (!drops) return false;
    }
    if (wound.dead(body.kind)) {
        // Two points can form two separate one-point orbs.
        const unsigned reserve = (drops ? drops->size() + (rewarded ? 2 : 0) : 0) + saddle_drop(ctx, body, rewarded);
        if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve))) return false;
    }
    // Damage belongs to this projectile root. The target keeps its
    // opening-list slot and its own timers still run at most once.
    auto& active = *ctx.entity(id);
    unseat(ctx, active, p);
    active.animal() = p;
    publish_animal_extra(active, body);
    detail::assign_attacker(active, body.animal_attacker());
    active.velocity = body.velocity;
    active.own_random = body.own_random;
    detail::arrow_sound_origin(ctx, body, body.position, {damage, before, body.animal_health(), protected_hit}, 0, &projectile);
    detail::record_mob_or_projectile(ctx, body, projectile, impact, owner, shot && shot->piercing(), blast);
    ctx.record(detail::magic_impact(projectile) ? TraceKind::animal_splash_hurt : TraceKind::animal_arrow_hurt,
               contracts::block_of(body.position), id.value,
               contracts::encode_animal_health(body.animal_health()), contracts::encode_animal_health(before));
    if (drops) emit_drops(ctx, body, body.position, *drops);
    if (wound.dead(body.kind)) drop_saddle(ctx, body, body.position, rewarded);
    if (wound.dead(body.kind)) animal_experience(ctx, body, body.position, p.timers.age < 0, drops && rewarded);
    return true;
}

bool hit_projectile(RuleContext& ctx, const Entity& projectile, EntityId id, contracts::Vec3 impact,
                    float damage, contracts::PlayerKey owner, const PlayerArrow* shot, detail::BlastImpact blast = {}) {
    const auto* target = ctx.peek_entity(id);
    // A fireball, a wind charge or lit TNT stops a shot without having a life to lose.
    if (target && (target->directional_projectile() || target->kind == EntityKind::primed_tnt)) return false;
    if (!target || !accepts_arrow(*target) || owner == contracts::PlayerKey{} ||
        !ctx.presence_of(owner) || damage <= 0 || ctx.bundle().rules->id != contracts::portal_rules) {
        if (!target || ctx.bundle().rules->id != contracts::portal_rules)
            return apply_projectile(ctx, projectile, id, impact, damage, owner, shot, blast);
        // The death itself looks at whom the victim remembers. This blow
        // is remembered only now, and it can be the last one.
        const Entity source = projectile;
        const auto feet = target->position;
        const bool first = !target->animal_attacker().player && !detail::roses::claimed(ctx, *target);
        if (!apply_projectile(ctx, projectile, id, impact, damage, owner, shot, blast)) return false;
        const auto* left = ctx.peek_entity(id);
        if (left && accepts_arrow(*left)) detail::roses::wounded(ctx, id, source);
        else if (first && detail::roses::wither_behind(ctx, source) != entity::Uuid{}) detail::roses::grow(ctx, feet);
        return true;
    }

    // Lethal hits can remove or replace the target, and spawning drops
    // can invalidate the projectile. Keep only stable values across commit.
    const auto health = [](const Entity& body) {
        if (body.has_ground_body()) return body.hostile_mob().health;
        if (body.undead_family()) return body.undead().health;
        if (body.kind == EntityKind::endermite) return body.endermite().health;
        if (body.fish_family()) return body.fish().health;
        return body.animal_health();
    };
    const auto before = health(*target);
    Criterion event{.trigger = "minecraft:player_hurt_entity", .type = entity_kind_name(target->kind),
                    .at = contracts::block_of(target->position), .target = target->position,
                    .direct = entity_kind_name(projectile.kind), .dealt = damage};
    const auto victim = detail::criteria::describe(*target);
    event.variant = victim.variant;
    event.baby = victim.baby;
    event.gear = victim.gear;
    event.damage = projectile.kind == EntityKind::end_crystal || blast.radial ? "minecraft:player_explosion" :
                   projectile.kind == EntityKind::wither_skull ? "minecraft:wither_skull" :
                   projectile.kind == EntityKind::shulker_bullet ? "minecraft:mob_projectile" :
                   projectile.kind == EntityKind::snowball ? "minecraft:thrown" :
                   projectile.kind == EntityKind::llama_spit ? "minecraft:spit" :
                   projectile.wind_charge() ? "minecraft:wind_charge" :
                   projectile.fireball_family() ? "minecraft:fireball" :
                   projectile.kind == EntityKind::trident ? "minecraft:trident" :
                   projectile.kind == EntityKind::firework_rocket ? "minecraft:fireworks" :
                   detail::magic_impact(projectile) ? "minecraft:indirect_magic" : "minecraft:arrow";
    if (projectile.kind == EntityKind::minecart) event.direct = "minecraft:tnt_minecart";
    if (shot) event.weapon = shot->weapon;
    if (shot && shot->piercing()) event.victims = detail::criteria::shot_down(ctx, *shot);
    const auto victim_uuid = target->uuid;
    if (!apply_projectile(ctx, projectile, id, impact, damage, owner, shot, blast)) return false;
    const auto* remaining = ctx.peek_entity(id);
    const auto after = remaining ? health(*remaining) : 0.f;
    event.taken = std::max(0.f, before - after);
    const bool lethal = before > 0 && after <= 0;
    if (lethal) statistics::defeat(ctx, ctx.player(owner), event.type, victim_uuid.text());
    if (lethal && event.damage == "minecraft:arrow") event.victims.push_back(victim);
    ctx.attack_credit(owner, std::move(event), lethal);
    return true;
}
} // namespace

void hit_snowball_animal(RuleContext& ctx, const Entity& ball, EntityId id, contracts::Vec3 impact) {
    const auto* victim = ctx.peek_entity(id);
    const auto& thrown = ball.kind == EntityKind::ender_pearl ? ball.ender_pearl().thrown :
                         ball.kind == EntityKind::egg ? ball.egg().thrown : ball.snowball().thrown;
    if (!victim || !accepts_arrow(*victim) || !thrown ||
        ctx.bundle().rules->id != contracts::portal_rules) return;
    if (victim->kind == EntityKind::blaze && ball.kind == EntityKind::snowball) {
        (void)hit_projectile(ctx, ball, id, impact, 3.f, thrown->owner, nullptr);
        return;
    }
    zero_contact(ctx, ball, *victim, thrown->owner, impact);
}

bool sting_creature(RuleContext& ctx, const Entity& source, EntityId id) {
    return hit_projectile(ctx, source, id, source.position, 1.f + source.fish().puff, {}, nullptr);
}

bool hit_arrow_animal(RuleContext& ctx, const Entity& arrow, EntityId id, contracts::Vec3 impact, int damage) {
    const auto& shot = arrow.arrow().shot;
    return shot && hit_projectile(ctx, arrow, id, impact, static_cast<float>(damage), shot->player_owner(), &*shot);
}

bool hit_splash_animal(RuleContext& ctx, const Entity& potion, EntityId id, int damage) {
    if (potion.kind == EntityKind::area_effect_cloud && potion.area_cloud().dragon_breath()) {
        const auto actor = detail::fireball_actor(ctx, potion.area_cloud().dragon_owner, potion.position);
        return hit_projectile(ctx, potion, id, potion.position, static_cast<float>(damage), actor.player, nullptr);
    }
    const auto owner = detail::potion_owner(potion);
    return hit_projectile(ctx, potion, id, potion.position, static_cast<float>(damage), owner, nullptr);
}

bool in_void(const RuleContext& ctx, const Entity& body) {
    return body.position.y < static_cast<double>(ctx.world().min_y) - 64;
}

std::expected<void, CowError>
advance_breeding(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started) {
    const auto* previous = ctx.peek_entity(id);
    if (!previous || !eligible_record(*previous, previous->kind) || previous->last_tick >= ctx.now() || started >= ctx.now() ||
        !valid_animal_height(*previous, ctx.bundle(), ctx.world())) return std::unexpected(CowError::invalid);
    auto self = *previous;
    const auto start = self.position;
    auto& brain = self.animal().activity;
    if (brain.walking() && (!ctx.bundle().rules || ctx.bundle().rules->id != contracts::portal_rules ||
        (ctx.bundle().protocol != 769 && ctx.bundle().protocol != 772) ||
        !breeding_host(self.kind, brain.origin, ctx.dimension()) || !ctx.final_ids()))
        return std::unexpected(CowError::unsupported);
    if (self.last_tick <= started || self.animal().timers.in_love) self.animal().timers.grazing = 0;
    if (!brain.walking() && self.last_tick <= started) brain.restart();
    ArrowTurn effects;
    const bool pushed = self.animal().fixed_profile() && self.velocity != contracts::Vec3{};
    if (brain.origin == BreedOrigin::born || brain.walking() || pushed || self.animal().fixed_motion() ||
        self.animal_traits().held_motion ||
        self.animal().timers.arrow_fire ||
        !self.animal_effects().empty() || in_void(ctx, self)) {
        auto& wound = self.animal().injury;
        advance_injury(self, in_void(ctx, self), effects);
        if (wound.death_time == 20) {
            const bool impact = wound.landed || wound.arrow_damage;
            const auto reason = impact ? RemovalReason::hurt : RemovalReason::fell_out_of_world;
            ctx.record(contracts::TraceKind::entity_removed, contracts::block_of(start), id.value,
                       static_cast<std::uint64_t>(reason), impact ? static_cast<std::uint64_t>(self.kind) : 0);
            ctx.remove_entity(id);
            return {};
        }
        // The last credited turn still rewards a lethal opening fire pulse,
        // but the clock expires before a wither pulse or a landing.
        if (auto& credit = self.animal().player_credit; credit && !wound.dead(self.kind)) --credit;
        // Age a zero-point wound at the same time as a damaging one.
        if (auto& timer = self.animal().snow_contact; timer && *timer) --*timer;
        advance_effects(self, effects);
        if (effects.frightened) detail::leisure::frighten(ctx.bundle(), self.animal());
        if (pushed || self.animal().fixed_motion() || self.animal_traits().held_motion) move_fixed_victim(ctx, self);
        if (auto& timer = self.animal().snow_contact; timer) {
            if (!*timer && (!self.animal().fixed_profile() || self.animal().fixed_wound() ||
                            self.velocity == contracts::Vec3{}))
                timer.reset();
        }
        if (wound.dead(self.kind)) {
            brain.cancel();
            self.animal().timers.grazing = 0;
            self.animal().food_follow = {};
            self.animal().leisure = {};
            if (brain.walking()) coast_adult(ctx, self);
            else move_calf(ctx, self);
            CowUpdate next{self.animal(), self.own_random};
            return commit_turn(ctx, self, start, next, effects);
        }
        if (ctx.bundle().rules->id == contracts::portal_rules && (brain.walking() || brain.origin == BreedOrigin::born))
            detail::leisure::attend(ctx, self, self.animal().leisure);
        if (brain.walking()) return advance_walking_adult(ctx, self, slot, started, effects);
        if (brain.origin == BreedOrigin::stationary) {
            const auto species = *animal_species(self.kind);
            const auto& timers = self.animal().timers;
            const auto state = advance({species, timers, self.own_random});
            if (!state) return std::unexpected(CowError::invalid);
            if (timers.age == -1) self.position = detail::mature_position(ctx, start, species);
            CowUpdate next{self.animal(), state->after.random_state};
            next.after.timers = state->after.timers;
            next.laid_egg = state->laid_egg;
            return commit_turn(ctx, self, start, next, effects);
        }
    } else if (auto& credit = self.animal().player_credit; credit) {
        --credit;
    }
    std::array<const Entity*, 2> local{};
    std::vector<const Entity*> herd;
    std::size_t count{};
    if (self.animal().timers.in_love > 0 || brain.target != entity::Uuid{}) {
        // The controlled fixtures include separations up to eight blocks. A
        // blow may already have lifted this body from the height of the others.
        // Query only loaded columns. Retain exact encounter order when a
        // larger group outgrows the allocation-free two-peer buffer.
        const auto p = contracts::block_of(start);
        for (auto candidate : ctx.entities_in_cells({p.x - 8, p.y, p.z - 8}, {p.x + 8, p.y, p.z + 8})) {
            if (candidate == id) continue;
            const auto* other = ctx.peek_entity(candidate);
            if (!other || other->kind != self.kind || other->returns ||
                other->animal().activity.walking() || other->position.y != self.position.y) continue;
            // A stationary summon may have a positive love counter while
            // growing or cooling down. Its own turn resolves that state.
            if (other->animal().injury.dead(other->kind) || other->animal().timers.age ||
                other->animal().timers.in_love <= 0) continue;
            if (count < local.size()) local[count++] = other;
            else {
                if (herd.empty()) herd.assign(local.begin(), local.end());
                herd.push_back(other);
            }
        }
    }
    const auto peers = herd.empty() ? std::span(local).first(count) : std::span(herd);
    auto next = plan_breed_turn(self, peers, slot, ctx.game_rule("doMobLoot") != 0, ctx.data());
    if (!next) return std::unexpected(next.error());
    // It stands until it first strolls or follows; from then on it walks like
    // the others.
    if (ctx.bundle().rules->id == contracts::portal_rules && brain.origin == BreedOrigin::born && !next->after.timers.in_love &&
        ctx.final_ids() && breeding_host(self.kind, self.kind == EntityKind::cow ? BreedOrigin::walking_born : BreedOrigin::flock_born, ctx.dimension()) &&
        detail::leisure::advance(ctx, self, next->after, brain.next != BreedDecision::skip)) drift(ctx, self);
    else move_calf(ctx, self);
    if (self.animal().timers.age == -1) self.position = detail::mature_position(ctx, self.position, *animal_species(self.kind));
    graze(ctx, self, start, *next, brain.next != BreedDecision::skip && !detail::leisure::fleeing(next->after));
    return commit_turn(ctx, self, start, *next, effects);
}


bool matches_steering(const Entity& body, const CowSteering& steering, contracts::WorldShape shape) {
    if (!eligible_record(body)) return false;
    const auto& activity = body.animal().activity;
    if (activity.walking()) {
        if (steering != stored_steering(body)) return false;
    } else if (activity.origin != CowOrigin::born) return false;
    if (body.animal().timers.age || body.last_tick != steering.observed ||
        body.uuid != steering.owner || body.animal().activity.target != steering.target ||
        !shape.contains_position_y(body.position.y) || !(steering.yaw >= 0 && steering.yaw <= 360))
        return false;
    if (!steering.waypoint) return true;
    const auto point = *steering.waypoint;
    return steering.target != entity::Uuid{} && contracts::within_border(point) && shape.contains_y(point.y);
}


namespace {
bool dry_surface(BlockState state) noexcept {
    if (state == blocks::stone() || state == blocks::glass()) return true;
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id || state.registry_state() != registry::block(*id).default_state) return false;
    const auto name = registry::game_name(*id);
    return name == "dirt" || name == "grass_block";
}

// `rough` tells whether something else than air and plain cubes was read: the
// calibrated walk knows neither its shape nor what it costs.
GroundView terrain_at(RuleContext& ctx, bool moving = false, bool* rough = nullptr) {
    return {ctx.world(), [&ctx](contracts::ChunkPos p) { return ctx.chunk_generation(p).has_value(); },
            [&ctx, moving, rough](contracts::BlockPos p) {
                const auto state = ctx.block(p);
                if (state.is_unloaded()) return GroundCell::unknown;
                if (moving && state.is(BlockType::other) && ctx.bundle().rules->id == contracts::portal_rules) {
                    if (const auto block = registry::block_of(state.registry_state())) {
                        const auto name = registry::game_name(*block);
                        if (name == "sweet_berry_bush" || name == "powder_snow" || name == "cobweb") {
                            if (rough) *rough = true;
                            return GroundCell::open;
                        }
                    }
                }
                if (state.is_air() || (ctx.bundle().rules->id == contracts::portal_rules && detail::is_plate(state.type())))
                    return GroundCell::open;
                if (dry_surface(state)) return GroundCell::solid;
                if (rough) *rough = true;
                return GroundCell::barrier;
            }, moving ? &ctx : nullptr, rough};
}

std::expected<void, CowError> support_at(const GroundView& terrain, contracts::Vec3 position,
                                         contracts::AnimalSpecies species) {
    const std::array site{SpawnSite{species, 0, position}};
    const auto result = check_ground_group(terrain, site).front();
    if (result == SiteStatus::clear) return {};
    return std::unexpected(result == SiteStatus::unavailable ? CowError::unavailable : CowError::unsupported);
}

void apply_motion(RuleContext& ctx, Entity& body, const CowMotion& move) {
    const auto drop = body.position.y - move.position.y;
    body.position = move.position;
    body.velocity = move.velocity;
    body.on_ground = move.grounded;
    if (body.on_ground) body.fall_distance = 0;
    else if (drop > 0) {
        body.fall_distance = longer_fall(body.fall_distance, static_cast<float>(drop));
        if (ctx.bundle().rules->falls == contracts::FallDistance::before_landing)
            body.fall_distance = static_cast<float>(body.fall_distance);
    }
}

// Momentum, gravity and water over the real shapes of blocks.
void drift(RuleContext& ctx, Entity& body) {
    const auto start = body.position;
    const auto size = body_size(body, body.animal().timers.age);
    const auto water = detail::water_at(ctx, detail::entity_box(body));
    auto& v = body.velocity;
    for (auto* part : {&v.x, &v.y, &v.z})
        if (std::abs(*part) < .003) *part = 0;
    if (water.inside) {
        v = {v.x + water.push.x, v.y + water.push.y, v.z + water.push.z};
        if (water.depth > .4) v.y += .04;
    }
    const auto under = contracts::block_of({start.x, start.y - .5000001, start.z});
    const float drag = body.on_ground && ctx.world().contains_y(under.y) ? .91f * detail::slipperiness(ctx.block(under)) : .91f;
    contracts::Vec3 moved;
    const auto step = creature_displacement(std::exchange(body.contact.drag, CreatureDrag::none), v);
    body.on_ground = detail::move_entity(ctx, body.position, v, step, size.width, size.height, &body, &moved);
    if (body.on_ground || water.inside) body.fall_distance = 0;
    else if (moved.y < 0) {
        body.fall_distance = longer_fall(body.fall_distance, static_cast<float>(-moved.y));
        if (ctx.bundle().rules->falls == contracts::FallDistance::before_landing)
            body.fall_distance = static_cast<float>(body.fall_distance);
    }
    const double pull = gravity(body);
    if (water.inside) {
        v = {v.x * .8f, v.y * .8f - pull / 16., v.z * .8f};
        if (std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7) {
            const auto& p = body.position;
            if (!detail::in_blocks(ctx, physics::box_at({p.x + step.x, p.y + .6, p.z + step.z}, size.width, size.height))) v.y = .3;
        }
    } else v = {v.x * drag, (v.y - pull) * .98f, v.z * drag};
    if (body.kind == EntityKind::chicken && !body.on_ground && v.y < 0) v.y *= .6;
    // Without a known column at its new place it stays where it was.
    if (contracts::within_border(body.position) && valid_animal_height(body, ctx.bundle(), ctx.world()) &&
        ctx.chunk_generation(contracts::chunk_of(contracts::block_of(body.position)))) return;
    body.position = start;
    v = {};
}

void coast_adult(RuleContext& ctx, Entity& self) {
    // The calibrated coast has the size of an adult.
    if (self.animal().timers.age < 0) return drift(ctx, self);
    // A missing floor stops a pursuit, not gravity. Unsupported material
    // or an unknown swept column still prevents speculative movement.
    const CowMotion motion{self.position, self.velocity, self.on_ground, self.animal().activity.yaw,
                           {}, {}, gravity(self), self.contact.drag};
    const auto move = coast_cow(terrain_at(ctx, true), motion, *animal_species(self.kind));
    if (move) apply_motion(ctx, self, *move);
    else if (move.error() == NavigationError::unsupported) drift(ctx, self);
}

float usual_speed(EntityKind kind) noexcept {
    return kind == EntityKind::cow ? .2f : kind == EntityKind::sheep ? .23f : .25f;
}

// The walk over whatever is not a plain cube, with the way of the other
// walkers. Its next cell is kept in the same byte.
void walk_on_shapes(RuleContext& ctx, Entity& self, contracts::Vec3 goal, float factor, std::uint8_t& waypoint, float& yaw) {
    const auto size = body_size(self, 0);
    const auto cell = detail::path_anchor(self.position, 1);
    // The byte only describes a cell at a whole height: in the air and on low
    // shapes it plans again.
    (void)detail::steer_ground(ctx, self, {size.width, size.height, usual_speed(self.kind) * factor, 16.},
                               contracts::block_of(goal), waypoint, yaw, self.velocity);
    drift(ctx, self);
    if (detail::path_anchor(self.position, 1) != cell || !CowActivity::valid_waypoint(self.position, waypoint)) waypoint = 0;
}

// After a birth both parents finish the way to each other, up to the cell
// beside the mate's (nav_cost cobweb, nav_water pool shores). The rest of
// 6000 ticks tells the pair, which was less than three blocks apart.
bool finish_way(RuleContext& ctx, Entity& self, float& yaw) {
    constexpr int rested = 6000 - 120;
    if (self.animal().timers.age <= rested || !self.animal().activity.walking()) return false;
    const auto from = contracts::block_of(self.position);
    const Entity* mate{};
    double nearest = 16.;
    for (const auto key : ctx.entities_in_cells({from.x - 4, from.y - 4, from.z - 4}, {from.x + 4, from.y + 4, from.z + 4})) {
        const auto* other = key == self.id ? nullptr : ctx.peek_entity(key);
        if (!other || other->kind != self.kind || other->returns || other->animal().injury.dead(other->kind) ||
            other->animal().timers.age <= rested) continue;
        const auto dx = other->position.x - self.position.x, dy = other->position.y - self.position.y,
                   dz = other->position.z - self.position.z;
        const auto distance = dx * dx + dy * dy + dz * dz;
        if (distance > nearest || (mate && distance == nearest && other->id > mate->id)) continue;
        mate = other;
        nearest = distance;
    }
    if (!mate) return false;
    const auto goal = contracts::block_of(mate->position);
    if (std::abs(goal.x - from.x) + std::abs(goal.z - from.z) <= 1) return false;
    std::uint8_t waypoint{};
    walk_on_shapes(ctx, self, mate->position, 1.f, waypoint, yaw);
    return true;
}

// The `tempt_range` attribute, 10 blocks without a change, is how far food
// is seen (survival/creature_attributes).
std::optional<contracts::Vec3> food_source(RuleContext& ctx, const Entity& self, contracts::Vec3 feet) {
    const auto kind = self.kind;
    const auto food = [kind](const contracts::ItemStack& stack) {
        return !stack.empty() && !stack.damage && stack.components.empty() &&
               detail::breeding_food(kind, stack.item) && stack.count <= items::max_stack(stack);
    };
    // Presence order is by key, which also resolves exact distance ties.
    std::optional<contracts::Vec3> nearest;
    const auto range = ctx.bundle().rules->id == contracts::portal_rules ?
        self.attribute(contracts::AttributeKey::tempt_range, 10.) : 8.;
    double best = range * range;
    for (const auto& seen : ctx.presences()) {
        if (seen.spectator || seen.held > 8 || !contracts::within_border(seen.position)) continue;
        const double dy = seen.position.y - feet.y;
        const double dx = seen.position.x - feet.x, dz = seen.position.z - feet.z;
        const double distance = dx * dx + dy * dy + dz * dz;
        if (distance > best || (nearest && distance == best)) continue;
        const auto* player = ctx.peek_player(seen.player);
        if (!player || !player->avatar) continue;
        const auto& a = *player->avatar;
        if (a.position != seen.position || a.dimension != ctx.dimension() || seen.held != a.held ||
            a.living.dead || !(a.living.health > 0) || a.game_mode == 3 ||
            !circuit::valid_player_mode(a.game_mode, ctx.bundle().rules->id == contracts::portal_rules)) continue;
        if (!food(player->slots[contracts::hotbar_first + seen.held]) && !food(player->slots[contracts::offhand_slot]))
            continue;
        nearest = seen.position;
        best = distance;
    }
    return nearest;
}

bool approach_food(RuleContext& ctx, Entity& self, AnimalPayload& next, bool decision) {
    auto& f = next.food_follow;
    if (f.cooldown) {
        --f.cooldown;
        return false;
    }
    if (!f.active && !decision) return false;
    const auto feet = self.position;
    const auto target = food_source(ctx, self, feet);
    if (!target && decision) {
        // The turn noticing food removal is the first of 100 idle turns.
        if (f.active) f = {false, 99, 0};
        return false;
    }
    const auto species = *animal_species(self.kind);
    // Only an established pursuit may steer in flight. A newly spawned
    // actor or one that lost the target must first find support again.
    if (!self.on_ground && !f.active) {
        f = {};
        return false;
    }
    const auto waypoint = saved_waypoint(feet, f.waypoint);
    f.waypoint = 0;
    auto goal = feet;
    if (target) {
        const auto dx = target->x - feet.x, dy = target->y - feet.y, dz = target->z - feet.z;
        // Crossing the approximate braking radius between sensor
        // evaluations still permits the last step of an active leg.
        // A stopped leg cannot restart on the intervening turn.
        if (dx * dx + dy * dy + dz * dz < 2.5 * 2.5 && (decision || !waypoint)) {
            if (next.timers.in_love) f = {};
            return false;
        }
        goal = *target;
    } else if (waypoint) {
        goal.x = waypoint->x + .5;
        goal.z = waypoint->z + .5;
    } else return false;
    const auto input = ctx.bundle().protocol == 769 ? WalkingInput::damped : WalkingInput::direct;
    bool rough = false;
    const auto terrain = terrain_at(ctx, true, &rough);
    const CowMotion motion{feet, self.velocity, self.on_ground, next.activity.yaw, waypoint,
                           AnimalMotionEffects::read(self.animal_effects(), self.animal_effect_profile().detached,
                                                     self.contact.frost_modifier ? self.frozen_ticks : 0)
                               .leaping(self.attribute(contracts::AttributeKey::jump_strength, .42f)),
                           gravity(self), self.contact.drag, saved_speed(self)};
    const auto move = follow_food(terrain, motion, goal, input, species);
    if (!move || rough || !has_walking_floor(terrain, move->position, species)) {
        const float factor = self.kind == EntityKind::cow ? 1.25f : self.kind == EntityKind::pig ? 1.2f :
                             self.kind == EntityKind::sheep ? 1.1f : 1.f;
        walk_on_shapes(ctx, self, goal, factor, f.waypoint, next.activity.yaw);
        f.active = true;
        return true;
    }
    if (!remember_waypoint(f.waypoint, *move)) {
        f = {};
        return false;
    }
    f.active = true;
    next.activity.yaw = move->yaw;
    apply_motion(ctx, self, *move);
    return true;
}

// Courtship where the calibrated walk over plain cubes does not apply. False
// without a mate, before or now: then the turn is free for something else.
std::expected<bool, CowError>
court_on_shapes(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started, const ArrowTurn& effects) {
    auto& activity = self.animal().activity;
    if (self.last_tick <= started) activity.restart();
    const auto start = self.position;
    const auto at = contracts::block_of(start);
    std::vector<const Entity*> others;
    std::vector<Cow> peers;
    for (const auto key : ctx.entities_in_cells({at.x - 8, at.y - 5, at.z - 8}, {at.x + 8, at.y + 5, at.z + 8})) {
        const auto* other = key == self.id ? nullptr : ctx.peek_entity(key);
        if (!other || other->kind != self.kind || other->returns || other->animal().injury.dead(other->kind) ||
            other->animal().timers.age || other->animal().timers.in_love <= 0) continue;
        // As in the calibrated walk, a commanded body is no mate to walk to.
        if (other->animal().activity.origin != CowOrigin::stationary && !other->animal().activity.walking()) continue;
        peers.push_back(pose(*other));
        // The pairing compares distances in the plane.
        peers.back().position.y = start.y;
        others.push_back(other);
    }
    CowUpdate next{self.animal(), self.own_random};
    std::optional<Courtship> prior;
    if (activity.target != entity::Uuid{}) prior = Courtship{activity.target, activity.elapsed};
    CowTurn turn{evaluate(next.after.activity, slot), ctx.game_rule("doMobLoot") != 0};
    const auto mate = [&](entity::Uuid id) {
        const auto found = std::ranges::find(others, id, [](const Entity* e) { return e->uuid; });
        return found == others.end() ? nullptr : *found;
    };
    if (prior)
        if (const auto* other = mate(prior->target); other && std::abs(other->position.y - start.y) > 1.) turn.evaluate = false;
    const auto pairing = pair_herd(pose(self), peers, prior, turn);
    if (!pairing) return std::unexpected(CowError::invalid);
    next.after.food_follow = {};
    const auto finished = finish_turn(next, others, *pairing, ctx.data());
    if (!finished) return std::unexpected(finished.error());
    auto& brain = next.after.activity;
    if (!prior && brain.target == entity::Uuid{}) return false;
    if (const auto* other = mate(brain.target)) {
        auto waypoint = prior && prior->target == brain.target ? activity.waypoint_code : std::uint8_t{};
        walk_on_shapes(ctx, self, other->position, 1.f, waypoint, brain.yaw);
        brain.waypoint_code = waypoint;
    } else coast_adult(ctx, self);
    if (const auto done = commit_turn(ctx, self, start, next, effects); !done) return std::unexpected(done.error());
    return true;
}

std::expected<void, CowError>
advance_walking_adult(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started, const ArrowTurn& effects) {
    auto& animal = self.animal();
    if (self.kind == EntityKind::pig && detail::mounts::steered(ctx, self)) {
        // Movement comes from the controlling client. Do not compete for
        // the same turn with food pursuit or mate navigation.
        animal.food_follow = {};
        animal.activity.cancel();
        animal.leisure.stop();
        CowUpdate idle{animal, self.own_random};
        (void)evaluate(idle.after.activity, slot);
        const auto finished = finish_turn(idle, {}, Pairing{}, ctx.data());
        if (!finished) return std::unexpected(finished.error());
        return commit_turn(ctx, self, self.position, idle, effects);
    }
    // Reproductive cooldown blocks another meal. It does not prevent
    // adult cows and sheep from following wheat, even when a willing
    // adult is still looking for a partner.
    const bool follows_wheat = self.kind == EntityKind::cow || self.kind == EntityKind::sheep;
    const bool eligible = follows_wheat ? animal.timers.age >= 0 : !animal.timers.age && !animal.timers.in_love;
    if (self.last_tick <= started || !eligible) animal.food_follow = {};
    const auto& brain = self.animal().activity;
    const auto v = self.velocity;
    // A fright comes before courtship and food (creatures/alarms).
    const bool flees = ctx.bundle().rules->id == contracts::portal_rules && detail::leisure::fleeing(animal);
    if (!flees && (animal.timers.in_love || brain.target != entity::Uuid{})) {
        // Without a mate in sight it strolls on.
        const auto before = animal.leisure;
        animal.leisure.stop();
        if (std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}) <= 1) {
            // Use the current turn's injury countdown, not the pre-turn record.
            const auto active = pursue(ctx, self, slot, started, stored_steering(self), effects);
            if (active) return {};
            // Unsupported terrain or a lost mate ends the leg. Corrupt
            // records and exhausted identities are never idle turns.
            if (active.error() != CowError::unsupported && active.error() != CowError::unavailable)
                return std::unexpected(active.error());
            const auto courted = court_on_shapes(ctx, self, slot, started, effects);
            if (!courted) return std::unexpected(courted.error());
            if (*courted) return {};
        }
        animal.leisure = before;
    }

    CowUpdate idle{self.animal(), self.own_random};
    if (self.last_tick <= started) idle.after.activity.restart();
    const bool decision = evaluate(idle.after.activity, slot);
    const auto finished = finish_turn(idle, {}, Pairing{}, ctx.data());
    if (!finished) return std::unexpected(finished.error());
    const auto start = self.position;
    const bool current = ctx.bundle().rules->id == contracts::portal_rules;
    if (!flees && ((eligible && approach_food(ctx, self, idle.after, decision)) || finish_way(ctx, self, idle.after.activity.yaw)))
        idle.after.leisure.stop();
    else if (current && detail::leisure::advance(ctx, self, idle.after, decision)) drift(ctx, self);
    else coast_adult(ctx, self);
    if (self.animal().timers.age == -1) self.position = detail::mature_position(ctx, self.position, *animal_species(self.kind));
    graze(ctx, self, start, idle, decision && !flees);
    return commit_turn(ctx, self, start, idle, effects);
}
} // namespace

bool can_place_mobile_animal(RuleContext& ctx, contracts::Vec3 position, contracts::AnimalSpecies species) {
    return support_at(terrain_at(ctx), position, species).has_value();
}

std::expected<CowSteering, CowError>
advance_mobile_cow(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started, CowSteering steering) {
    const auto& bundle = ctx.bundle();
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return std::unexpected(CowError::unsupported);
    const auto* previous = ctx.peek_entity(id);
    if (!previous || previous->id != id || previous->last_tick >= ctx.now() || started >= ctx.now() ||
        !matches_steering(*previous, steering, ctx.world()) || previous->animal().injury.dead(previous->kind))
        return std::unexpected(CowError::invalid);
    return pursue(ctx, *previous, slot, started, steering, {});
}

namespace {
std::expected<CowSteering, CowError>
pursue(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started, CowSteering steering,
       const ArrowTurn& effects) {
    const auto& bundle = ctx.bundle();
    const auto id = self.id;
    auto& activity = self.animal().activity;
    const bool persistent = activity.walking();
    if (self.last_tick <= started) {
        activity.restart();
        steering.waypoint.reset();
    }
    bool rough = false;
    const auto terrain = terrain_at(ctx, true, &rough);
    const auto species = *animal_species(self.kind);
    if (!has_walking_floor(terrain, self.position, species)) return std::unexpected(CowError::unavailable);
    const auto start = contracts::block_of(self.position);
    std::vector<const Entity*> others;
    std::vector<Cow> peers;
    std::set<contracts::EntityId> ids;
    for (const auto key : ctx.entities_in_cells({start.x - 8, start.y - 5, start.z - 8},
                                               {start.x + 8, start.y + 5, start.z + 8})) {
        if (key == id) continue;
        const auto* other = ctx.peek_entity(key);
        if (!other || other->kind != self.kind || other->returns) continue;
        if (other->id != key || !eligible_record(*other, self.kind)) return std::unexpected(CowError::invalid);
        if (!ids.insert(key).second) return std::unexpected(CowError::duplicate);
        if (other->animal().injury.dead(other->kind) || other->animal().timers.age ||
            other->animal().timers.in_love <= 0) continue;
        // Support stationary mates and an isolated pair of walking adults.
        // Do not turn a zero-speed command or a calf into a mobile target.
        if (other->animal().activity.origin != CowOrigin::stationary &&
            !(persistent && other->animal().activity.walking()))
            return std::unexpected(CowError::unsupported);
        if ((!persistent || self.kind != EntityKind::cow) && other->position.y != self.position.y)
            return std::unexpected(CowError::unsupported);
        if (const auto ok = support_at(terrain, other->position, species); !ok) return std::unexpected(ok.error());
        peers.push_back(pose(*other));
        others.push_back(other);
    }
    if (peers.size() > 1 && std::ranges::any_of(peers, [](const Cow& peer) { return !peer.timers.no_ai; }))
        return std::unexpected(CowError::unsupported);
    CowUpdate next{self.animal(), self.own_random};
    std::optional<Courtship> prior;
    if (activity.target != entity::Uuid{}) prior = Courtship{activity.target, activity.elapsed};
    const CowTurn turn{evaluate(next.after.activity, slot), ctx.game_rule("doMobLoot") != 0};
    const CowMotion body{self.position, self.velocity, self.on_ground, steering.yaw, steering.waypoint,
                         AnimalMotionEffects::read(self.animal_effects(), self.animal_effect_profile().detached,
                                                   self.contact.frost_modifier ? self.frozen_ticks : 0)
                             .leaping(self.attribute(contracts::AttributeKey::jump_strength, .42f)),
                         gravity(self), self.contact.drag, saved_speed(self)};
    const auto input = bundle.protocol == 769 ? WalkingInput::damped : WalkingInput::direct;
    const auto move = plan_cow_approach(terrain, pose(self), peers, body, prior, turn, input);
    if (!move) {
        if (move.error() == NavigationError::invalid) return std::unexpected(CowError::invalid);
        return std::unexpected(move.error() == NavigationError::unavailable ? CowError::unavailable : CowError::unsupported);
    }
    if (!move->path || move->path == PathEnd::incomplete) return std::unexpected(CowError::unavailable);
    // Where plain cubes leave no whole way, the real shapes may.
    if (persistent && (rough || *move->path == PathEnd::blocked)) return std::unexpected(CowError::unsupported);
    if (*move->path == PathEnd::exhausted ||
        (move->motion.position.y != self.position.y &&
         (!persistent || self.kind != EntityKind::cow || peers.size() != 1 || !peers.front().timers.no_ai)))
        return std::unexpected(CowError::unsupported);
    if (!has_walking_floor(terrain, move->motion.position, species)) return std::unexpected(CowError::unavailable);
    // Only a selected courtship route replaces the wheat waypoint.
    next.after.food_follow = {};
    const auto finished = finish_turn(next, others, move->pairing, ctx.data());
    if (!finished) return std::unexpected(finished.error());
    if (persistent && !remember(next.after.activity, move->motion))
        return std::unexpected(CowError::unsupported);
    const auto origin = self.position;
    apply_motion(ctx, self, move->motion);
    auto commit = commit_turn(ctx, self, origin, next, effects);
    if (!commit) return std::unexpected(commit.error());
    if (persistent) return stored_steering(*ctx.peek_entity(id));
    return CowSteering{self.uuid, next.after.activity.target, ctx.now(), move->motion.yaw, move->motion.waypoint};
}

} // namespace
// Lava sets the fire clock even when a stronger wound or resistance
// prevents damage. Its impact follows the ordinary opening burn tick.
void check_cauldron(RuleContext& ctx, EntityId id, contracts::Vec3 opening) {
    const auto& moved = *ctx.peek_entity(id);
    if (immune_to_fire(moved.kind)) return;
    const bool mite = moved.kind == EntityKind::endermite;
    const auto visit = [mite](auto& e, auto&& use) {
        if (e.fish_family()) use(e.fish().fire); // idle at 0 or -1
        else if (e.has_ground_body()) use(e.hostile_mob().activity.arrow_fire);
        else if (e.undead_family()) use(e.undead().activity.arrow_fire);
        else if (mite) use(e.endermite().activity.arrow_fire);
        else use(e.animal().timers.arrow_fire);
    };
    bool burning{};
    visit(moved, [&](const auto& fire) { burning = fire > 0; });
    const auto contact = detail::cauldron_contact(ctx, detail::entity_box(moved), burning, true, opening);
    if (!contact.in_lava && !contact.extinguished) return;
    auto& active = *ctx.entity(id);
    if (contact.extinguished) {
        burning = false;
        visit(active, [](auto& fire) { fire = 0; });
        using contracts::cauldron_event::Action;
        const auto what = animal_species(active.kind) ? Action::neutral_extinguished : Action::hostile_extinguished;
        ctx.record(TraceKind::cauldron_contact, contracts::block_of(active.position), id.value, 0,
                   contracts::cauldron_event::payload(what, active.position));
    }
    if (!contact.in_lava) return;
    if (!burning) {
        using contracts::cauldron_event::Action;
        ctx.record(TraceKind::cauldron_contact, contracts::block_of(active.position), id.value, 0,
                   contracts::cauldron_event::payload(Action::creature_ignited, active.position));
    }
    visit(active, [](auto& fire) { if (fire < 300) fire = 300; });
    note_ignition(active);
    lava_hurt(ctx, id);
}

namespace {
void expose(RuleContext& ctx, EntityId id, TraceKind type, float points, bool heat, std::uint32_t source = 0) {
    const vibration::HarmWatch watch(ctx, id);
    if (heat) {
        const auto& list = ctx.peek_entity(id)->animal_effects();
        static const auto immune = effects::id("fire_resistance").value();
        if (std::ranges::find(list, immune, &effects::Effect::id) != list.end()) return;
    }
    if (ctx.peek_entity(id)->fish_family()) {
        detail::expose_fish(ctx, id, type, points, source);
        return;
    }
    if (ctx.peek_entity(id)->has_ground_body()) {
        detail::expose_hostile_mob(ctx, id, type, points, source);
        return;
    }
    if (ctx.peek_entity(id)->undead_family()) {
        detail::expose_zombie(ctx, id, type, points, source);
        return;
    }
    auto& active = *ctx.entity(id);
    const bool mite = active.kind == EntityKind::endermite;
    const auto hp = mite ? active.endermite().health : active.animal_health();
    if (!hp) return;
    const auto window = mite ? active.endermite().hurt_time :
        active.animal().snow_contact.value_or(active.animal().injury.hurt_time);
    const float prior = !window || (!mite && active.animal().snow_contact) ? 0.f : detail::prior_impact(active);
    if (prior >= points || (!mite && window && !prior && !active.animal().snow_contact)) return;
    const auto after = std::max(0.f, hp - detail::animal_damage(active, points - prior));
    const bool drops = !after && ctx.game_rule("doMobLoot") && (mite || active.animal().timers.age >= 0);
    const bool rewarded = drops && (mite ? active.endermite().player_credit : active.animal().player_credit);
    auto body = active;
    std::optional<DeathDrops> loot{};
    if (mite) {
        auto& m = body.endermite();
        m.health = after;
        if (!window) detail::begin_endermite_hurt(m);
        if (!after) {
            m.player_credit = 0;
            m.activity = {.arrow_fire = m.activity.arrow_fire};
        }
        // The inline field ends at the full health; the raw points go beside it.
        detail::note_hostile_hit(m.activity, std::min(points, 8.f));
        detail::remember_impact(body, points);
    } else {
        auto& p = body.animal();
        p.injury.landed = false;
        p.injury.hurt_time = window ? window : 10;
        // Five points exceed a chicken's maximum even when Resistance
        // leaves it alive. Preserve the raw value for subsequent hits.
        apply_health(body, after, std::min(points, static_cast<float>(AnimalInjury::maximum(body.kind))));
        detail::remember_impact(body, points);
        p.activity.cancel();
        p.food_follow = {};
        p.timers.in_love = p.timers.grazing = 0;
        if (detail::leisure::frightens(type, source)) detail::leisure::frighten(ctx.bundle(), p);
        if (!after) p.player_credit = 0;
        if (drops) {
            loot = prepare_drops(ctx, body, p, {.credited = rewarded});
            if (!loot) throw std::invalid_argument("missing animal loot sequence");
        }
    }
    const unsigned reserve = (loot ? loot->size() : 0) + (rewarded ? mite ? 1 : 2 : 0) +
                             (!after && saddle_drop(ctx, body, rewarded));
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve)))
        throw std::overflow_error("cannot reserve environmental drops");
    if (const auto fault = entity_payload_fault(body))
        throw std::logic_error(std::format("invalid environmental injury of a {}: {}", entity_kind_name(body.kind), *fault));
    if (mite) {
        active.endermite() = body.endermite();
        detail::remember_impact(active, body.animal_effect_profile().high_hit);
    } else {
        unseat(ctx, active, body.animal());
        active.animal() = body.animal();
        publish_animal_extra(active, body);
    }
    detail::arrow_sound_origin(ctx, body, body.position, {points, hp, after, window != 0}, source);
    ctx.record(type, contracts::block_of(body.position), id.value,
               contracts::encode_animal_health(after), contracts::encode_animal_health(hp));
    if (loot) emit_drops(ctx, body, body.position, *loot);
    if (!after) drop_saddle(ctx, body, body.position, rewarded);
    if (!after && mite) {
        if (!detail::catalysts::absorb(ctx, body.position, 3) && rewarded) detail::award_experience(ctx, body.position, 3);
        if (detail::roses::claimed(ctx, body)) detail::roses::grow(ctx, body.position);
    } else if (!after) animal_experience(ctx, body, body.position, body.animal().timers.age < 0, rewarded);
}

} // namespace

void hit_environment(RuleContext& ctx, EntityId id, contracts::animal_arrow_event::Environment cause, bool soul) {
    using contracts::animal_arrow_event::Environment;
    const bool flame = cause == Environment::in_fire || cause == Environment::campfire;
    const auto kind = ctx.peek_entity(id)->kind;
    const bool sensitive = cause == Environment::freeze &&
                           (kind == EntityKind::magma_cube || kind == EntityKind::blaze || kind == EntityKind::strider);
    const auto points = cause == Environment::lightning_bolt || sensitive ? 5.f :
        cause == Environment::drown || (flame && soul) ? 2.f : 1.f;
    expose(ctx, id, TraceKind::animal_environment_hurt, points, flame || cause == Environment::hot_floor,
           contracts::animal_arrow_event::environment_flags(cause));
}

void burn_creature(RuleContext& ctx, EntityId id) {
    expose(ctx, id, TraceKind::animal_arrow_burn, 1.f, true);
}

void conduit_hit(RuleContext& ctx, EntityId id) {
    expose(ctx, id, TraceKind::animal_magic_hurt, 4.f, false);
}

void lava_hurt(RuleContext& ctx, EntityId id) {
    expose(ctx, id, TraceKind::animal_lava_hurt, 4.f, true);
}

std::optional<NamedWound> named_wound(std::string_view type) noexcept {
    using contracts::animal_arrow_event::Environment;
    if (type == "minecraft:on_fire") return NamedWound{TraceKind::animal_arrow_burn, 0, true};
    if (type == "minecraft:lava") return NamedWound{TraceKind::animal_lava_hurt, 0, true};
    if (type == "minecraft:magic") return NamedWound{TraceKind::animal_magic_hurt};
    if (type == "minecraft:wither") return NamedWound{TraceKind::animal_magic_hurt, contracts::animal_arrow_event::wither};
    constexpr std::pair<std::string_view, Environment> causes[]{
        {"minecraft:generic", Environment::generic}, {"minecraft:drown", Environment::drown},
        {"minecraft:in_wall", Environment::in_wall}, {"minecraft:cactus", Environment::cactus},
        {"minecraft:hot_floor", Environment::hot_floor}, {"minecraft:in_fire", Environment::in_fire},
        {"minecraft:campfire", Environment::campfire}, {"minecraft:freeze", Environment::freeze},
        {"minecraft:sweet_berry_bush", Environment::sweet_berry_bush},
        {"minecraft:lightning_bolt", Environment::lightning_bolt}};
    for (const auto& [name, cause] : causes)
        if (name == type)
            return NamedWound{TraceKind::animal_environment_hurt, contracts::animal_arrow_event::environment_flags(cause),
                              cause == Environment::in_fire || cause == Environment::campfire || cause == Environment::hot_floor};
    // The type itself travels above the flags until the wound is recorded.
    if (const auto harm = player::harm_of(type))
        return NamedWound{TraceKind::animal_environment_hurt, contracts::animal_arrow_event::environment_flags(Environment::named) |
                              static_cast<std::uint32_t>(*harm) << 24, living::fiery(*harm)};
    return {};
}

bool woundable(const Entity& e) noexcept {
    if (e.kind == EntityKind::armor_stand) return false;
    return e.kind == EntityKind::endermite || e.has_ground_body() || e.undead_family() || e.fish_family() || animal_species(e.kind);
}

bool vulnerable(RuleContext& ctx, const Entity& e, const NamedWound& wound, float amount) {
    if (amount <= 0) return false;
    if (wound.heat) {
        if (immune_to_fire(e.kind)) return false;
        static const auto immune = effects::id("fire_resistance").value();
        const auto& list = e.animal_effects();
        if (std::ranges::find(list, immune, &effects::Effect::id) != list.end()) return false;
    }
    if (e.fish_family()) {
        const auto& f = e.fish();
        return f.health && !f.invulnerable && !(f.hurt_time && amount <= f.last_hit);
    }
    if (e.undead_family() || e.has_ground_body())
        if (detail::contact_defense(ctx.data(), e, wound.kind, wound.source).immune) return false;
    if (e.has_ground_body()) return detail::hostile_impact(e, amount).has_value();
    if (e.undead_family()) {
        const auto& u = e.undead();
        return u.health && !u.invulnerable && !(u.protected_hit() && amount <= u.activity.last_hit);
    }
    const bool mite = e.kind == EntityKind::endermite;
    if (!(mite ? e.endermite().health : e.animal_health())) return false;
    if (!mite && e.animal().snow_contact) return true;
    const auto window = mite ? e.endermite().hurt_time : e.animal().injury.hurt_time;
    const auto prior = window ? detail::prior_impact(e) : 0.f;
    return !window || ((mite || prior) && prior < amount);
}

void wound(RuleContext& ctx, EntityId id, const NamedWound& wound, float amount) {
    expose(ctx, id, wound.kind, amount, wound.heat, wound.source);
}

namespace {
// Resolve in selector order. Death effects run only after we have
// reserved every drop, vehicle payload and command result destination.
struct CommandDeath {
    contracts::DimensionId level{};
    Entity body{};
    std::function<void()> discard{};
    std::optional<DeathDrops> farm{};
    std::optional<detail::CreatureDrops> other{};
    bool silent{}, baby{}, credited{};
};

void apply_death(RuleContext& ctx, const CommandDeath& change) {
    const CommandActorLevel scope(ctx, change.level);
    if (change.discard) {
        change.discard();
        return;
    }
    const auto& e = change.body;
    const auto feet = e.position;
    const auto cell = contracts::block_of(feet);
    auto& live = *ctx.entity(e.id);
    const auto aim = detail::aim_of(live);
    const auto before = live.has_ground_body() ? live.hostile_mob().health : 0.f;
    if (e.undead_family()) detail::apply_undead_wound(live, e);
    else if (e.uses_mob_payload()) live.mob() = e.mob();
    else if (e.has_ground_body()) live.hostile_mob() = e.hostile_mob();
    else if (e.fish_family()) live.fish() = e.fish();
    else if (e.kind == EntityKind::endermite) {
        live.endermite() = e.endermite();
        detail::remember_impact(live, 0.f);
    } else {
        unseat(ctx, live, e.animal());
        live.animal() = e.animal();
        publish_animal_extra(live, e);
    }
    ctx.record(TraceKind::command_kill, cell, e.id.value, static_cast<std::uint64_t>(e.kind),
               change.silent | (change.baby << 1) | (detail::submerged_drowned(ctx, e) ? 4 : 0) |
               (e.slime_family() ? e.mob().slime.size << 8 : 0) |
               (std::uint64_t{std::bit_cast<std::uint32_t>(before)} << 32));
    ctx.record(TraceKind::command_kill_origin, cell, contracts::double_bits(feet.x),
               contracts::double_bits(feet.y), contracts::double_bits(feet.z));
    if (e.kind == EntityKind::endermite) {
        if (!detail::catalysts::absorb(ctx, feet, 3) && change.credited) detail::award_experience(ctx, feet, 3);
        if (detail::roses::claimed(ctx, e)) detail::roses::grow(ctx, feet);
    } else if (animal_species(e.kind)) {
        if (change.farm) emit_drops(ctx, e, feet, *change.farm);
        drop_saddle(ctx, e, feet, change.credited);
        animal_experience(ctx, e, feet, change.baby, change.farm && change.credited);
    } else {
        detail::finish_creature_death(ctx, e, feet, change.other ? &*change.other : nullptr);
        if (e.zombie_family()) detail::call_reinforcements(ctx, e.id, false, aim); // one with a target calls help even then
    }
}
} // namespace

contracts::Result<std::function<void()>> plan_kill(RuleContext& ctx, std::span<const contracts::BoundActor> targets) {
    auto deaths = std::make_shared<std::vector<CommandDeath>>();
    deaths->reserve(targets.size());
    std::array<detail::mob_loot::Cursors, contracts::dimension_count> cursors;
    unsigned reserve{};
    const bool loot = ctx.game_rule("doMobLoot");
    for (const auto& target : targets) {
        const CommandActorLevel scope(ctx, target.level);
        const auto level = static_cast<unsigned>(target.level);
        if (!target.id.value) {
            const contracts::PlayerKey key{target.high, target.low};
            const auto* inv = ctx.peek_player(key);
            if (!inv || !inv->avatar || inv->avatar->dimension != target.level || inv->avatar->living.dead ||
                inv->avatar->awaiting_credits || !ctx.presence_of(key)) return std::unexpected(ErrorCode::not_usable);
            auto& change = deaths->emplace_back();
            change.level = target.level;
            change.discard = [&ctx, key] {
                auto& user = ctx.player(key);
                if (!player::hurt(ctx, user, *user.avatar, Harm::kill, std::numeric_limits<float>::max()))
                    throw std::logic_error("command kill player changed after admission");
                user.profile.enter();
                if (user.avatar->living.dead) ctx.remove_dead_player(key);
            };
            continue;
        }
        const auto* original = ctx.peek_entity(target.id);
        if (!original || original->uuid.high != target.high || original->uuid.low != target.low || dying_actor(*original))
            return std::unexpected(ErrorCode::unknown_entity);
        auto& change = deaths->emplace_back(target.level, *original);
        auto& e = change.body;
        if (e.kind == EntityKind::armor_stand) {
            change.discard = [&ctx, id=e.id, pos=contracts::block_of(e.position)] {
                ctx.record(TraceKind::entity_removed, pos, id.value, static_cast<std::uint64_t>(RemovalReason::hurt));
                ctx.remove_entity(id);
            };
            continue;
        }
        constexpr auto lethal = std::numeric_limits<float>::max();
        if (e.undead_family()) {
            auto& z = e.undead();
            change.silent = z.silent;
            change.baby = e.zombie_family() && e.zombie().baby;
            change.credited = loot && z.player_credit;
            z.hurt_time = 0;
            if (!detail::wound_zombie(e, lethal, false, false, true, true)) return std::unexpected(ErrorCode::not_usable);
        } else if (e.has_ground_body()) {
            auto& m = e.hostile_mob();
            change.silent = m.silent;
            change.baby = e.kind == EntityKind::cat && e.mob().cat().profile.age < 0;
            change.credited = loot && m.player_credit;
            m.hurt_time = 0;
            if (!detail::wound_hostile_mob(e, lethal, false, true, false, false, true))
                return std::unexpected(ErrorCode::not_usable);
        } else if (e.fish_family()) {
            auto& f = e.fish();
            change.credited = loot && f.player_credit;
            change.silent = f.silent;
            f.health = 0;
            f.activity = {};
            f.restored_hurt = f.player_credit = 0;
            f.hurt_time = 10;
            f.last_hit = lethal;
        } else if (e.kind == EntityKind::endermite) {
            auto& m = e.endermite();
            change.credited = loot && m.player_credit;
            m.health = m.player_credit = 0;
            detail::begin_endermite_hurt(m);
            m.activity = {.arrow_fire = m.activity.arrow_fire};
            detail::note_hostile_hit(m.activity, 8.f);
            reserve += change.credited;
            continue;
        } else if (animal_species(e.kind)) {
            auto& a = e.animal();
            change.baby = a.timers.age < 0;
            change.credited = loot && a.player_credit;
            a.injury.landed = false;
            apply_health(e, 0.f, static_cast<float>(AnimalInjury::maximum(e.kind)));
            a.injury.hurt_time = 10;
            a.player_credit = 0;
            a.activity.cancel();
            a.food_follow = {};
            a.timers.in_love = 0;
            a.timers.grazing = 0;
            detail::remember_impact(e, 0.f);
            reserve += saddle_drop(ctx, e, change.credited);
            if (loot && !change.baby) {
                change.farm = prepare_drops(ctx, e, a, {.credited = change.credited}, &cursors[level]);
                if (!change.farm) return std::unexpected(ErrorCode::not_usable);
                reserve += change.farm->size() + (change.credited ? 2 : 0);
            }
            continue;
        } else {
            auto remove = detail::plan_discard(ctx, target.id);
            if (!remove) return std::unexpected(remove.error());
            if (detail::cart::inventory(e)) reserve += detail::cart::break_capacity(ctx, e, false);
            change.discard = std::move(*remove);
            continue;
        }
        if (loot) {
            change.other = detail::preview_weapon_drops(ctx, e, change.credited, &cursors[level], false, nullptr, false);
            if (!change.other) return std::unexpected(ErrorCode::not_usable);
            reserve += change.other->reserve();
        } else if (equipped_kind(e.kind)) {
            change.other = detail::equipment_drops(e, {}, false, false, ctx.bundle().protocol == 769);
            reserve += change.other->reserve();
        }
    }
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve))) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, deaths] {
        for (const auto& change : *deaths) apply_death(ctx, change);
    };
}
} // namespace circuit::gameplay::animal

namespace circuit::gameplay::detail {

bool marine::bite(RuleContext& ctx, const Entity& actor, const Entity& victim, float damage) {
    return animal::hit_projectile(ctx, actor, victim.id, victim.position, damage, {}, nullptr);
}

void raiders::hit(RuleContext& ctx, const Entity& actor, const Entity& victim, float damage, contracts::PlayerKey player) {
    (void)animal::hit_projectile(ctx, actor, victim.id, victim.position, damage, player, nullptr);
}

void nether::strike_creature(RuleContext& ctx, const Entity& actor, const Entity& victim, float damage) {
    const auto id = victim.id;
    const auto dx = victim.position.x - actor.position.x, dz = victim.position.z - actor.position.z;
    const double resistance = push_resistance(victim);
    if (!animal::hit_projectile(ctx, actor, id, victim.position, damage, {}, nullptr)) return;
    const auto force = toss(ctx, actor.id, dx, dz, resistance);
    if (auto* target = ctx.entity(id)) {
        const auto v = target->velocity;
        const Vec3 next{v.x + force.x, v.y + force.y, v.z + force.z};
        if (valid_velocity(next)) target->velocity = next;
    }
}

void wardens::strike_creature(RuleContext& ctx, const Entity& actor, const Entity& victim, Vec3 unit) {
    const bool sonic = sonic_impact(actor);
    const float amount = sonic ? 10.f : melee_strength(ctx, actor, 30.f);
    const auto id = victim.id;
    const double scale = 1. - push_resistance(victim);
    // The common hit resolves the normal hurt impulse and any lethal
    // drops. Reacquire by identity before applying the second impulse.
    if (!animal::hit_projectile(ctx, actor, id, victim.position, amount, {}, nullptr) || scale <= 0.) return;
    auto* target = ctx.entity(id);
    if (!target) return;
    auto v = target->velocity;
    if (sonic) {
        v.x += 2.5 * scale * unit.x;
        v.y += .5 * scale * unit.y;
        v.z += 2.5 * scale * unit.z;
    } else {
        const auto push = damage::knock({v.x, v.y, v.z}, .75 * scale, unit.x, unit.z, target->on_ground);
        v = {push.x, push.y, push.z};
    }
    if (valid_velocity(v)) target->velocity = v;
}

bool hit_trident_creature(RuleContext& ctx, const Entity& target, const Entity& spear, contracts::Vec3 impact) {
    if (spear.kind != EntityKind::trident || !spear.matches_kind() || !spear.id.value ||
        !target.id.value || target.id == spear.id || !contracts::within_border(impact) ||
        !animal::accepts_arrow(target)) return false;
    const auto& shot = spear.trident();
    if (!shot.left_owner && shot.mob_owner != entity::Uuid{} && shot.mob_owner == target.uuid) return false;
    // Both releases give these four species the full bonus on dry land.
    // Water alone gives none to other creatures, including drowned.
    const auto level = target.fish_family() ? trident_attributes(shot.projectile, ctx.data()).impaling : 0;
    return animal::hit_projectile(ctx, spear, target.id, impact, 8.f + 2.5f * level, shot.owner, nullptr);
}

bool direct_fireball_hit(RuleContext& ctx, const Entity& projectile, contracts::EntityId id,
                         contracts::Vec3 at, contracts::PlayerKey owner) {
    const auto* target = ctx.peek_entity(id);
    if (!target || !animal::accepts_arrow(*target)) return false;
    if (projectile.kind == EntityKind::wither_skull || projectile.kind == EntityKind::shulker_bullet) {
        const bool skull = projectile.kind == EntityKind::wither_skull;
        const auto shooter = fireball_actor(ctx, projectile.fireball().owner, at);
        const float damage = skull ? (shooter.living() ? 8.f : 5.f) : 4.f;
        return animal::hit_projectile(ctx, projectile, id, at, damage, owner, nullptr);
    }
    if (projectile.wind_charge() || projectile.kind == EntityKind::llama_spit)
        return animal::hit_projectile(ctx, projectile, id, at, 1.f, owner, nullptr);
    // A player-owned large fireball can kill a ghast even though the
    // species is fireproof. An explicit immunity still blocks the hit.
    const bool returned = target->kind == EntityKind::ghast && projectile.kind == EntityKind::fireball &&
                          owner != contracts::PlayerKey{};
    if (!returned && animal::immune_to_fire(target->kind)) return false;
    static const auto immune = effects::id("fire_resistance").value();
    const auto& list = target->animal_effects();
    if (std::ranges::find(list, immune, &effects::Effect::id) != list.end()) return false;
    const float damage = returned ? 1000.f : projectile.kind == EntityKind::small_fireball ? 5.f : 6.f;
    return animal::hit_projectile(ctx, projectile, id, at, damage, owner, nullptr);
}

bool hit_blast_creature(RuleContext& ctx, const Entity& victim, const Entity& source, float amount,
                        contracts::PlayerKey owner, EntityId initiator) {
    if ((source.kind != EntityKind::creeper && source.kind != EntityKind::wither && source.kind != EntityKind::end_crystal &&
         source.kind != EntityKind::fireball && source.kind != EntityKind::wither_skull && source.kind != EntityKind::minecart &&
         source.kind != EntityKind::primed_tnt) ||
        source.id == victim.id || !animal::accepts_arrow(victim)) return false;
    return animal::hit_projectile(ctx, source, victim.id, source.position, amount, owner, nullptr,
                                  {source.kind == EntityKind::fireball || source.kind == EntityKind::wither_skull ||
                                   source.kind == EntityKind::minecart || source.kind == EntityKind::wither ||
                                   source.kind == EntityKind::primed_tnt || source.kind == EntityKind::end_crystal,
                                   initiator});
}

bool hit_creature_firework(RuleContext& ctx, const Entity& victim, const Entity& rocket, float damage) {
    if (rocket.kind != EntityKind::firework_rocket || !rocket.matches_kind() || !rocket.id.value ||
        !victim.id.value || victim.id == rocket.id || !contracts::within_border(rocket.position) ||
        !animal::accepts_arrow(victim)) return false;
    return animal::hit_projectile(ctx, rocket, victim.id, rocket.position, damage, rocket.rocket().owner, nullptr);
}

} // namespace circuit::gameplay::detail
