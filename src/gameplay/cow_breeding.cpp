// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/game_mode.hpp>
#include "animal_melee.hpp"
#include "animal_impact.hpp"
#include "animal_environment.hpp"
#include "cauldron_contact.hpp"
#include "entity_turn.hpp"
#include "animal_attacker.hpp"
#include "animal_resistance.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include "splash_contact.hpp"
#include "endermite.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <numbers>
#include <circuit/gameplay/animal_bounds.hpp>
#include "cow_breeding.hpp"
#include "cow_navigation.hpp"
#include "cow_contact.hpp"
#include "cow_group.hpp"
#include "animal_internal.hpp"
#include "fall.hpp"
#include <circuit/gameplay/attributes.hpp>
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace circuit::gameplay::animal {
namespace {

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

bool valid_breeding_activity(const EntityHeader& e, const AnimalPayload& p, bool floating) noexcept {
    const auto& brain = p.activity;
    const auto species = animal_species(e.kind);
    if (!species || !contracts::valid_animal(*species, p.timers.egg_lay_time.has_value()) ||
        !e.seeded || e.own_random > LevelRandom::mask || p.timers.no_ai || p.timers.in_love < 0 ||
        (p.timers.age && p.timers.in_love) || !valid_velocity(e.velocity) ||
        !std::isfinite(e.fall_distance) || e.fall_distance < 0 || e.piston_tick || e.piston_push != contracts::Vec3{})
        return false;
    if (!p.valid_snow_contact(e.kind, e.velocity)) return false;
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
        if (floating || !p.no_gravity || e.fall_distance || p.timers.age < 0 ||
            (!p.fixed_motion() && e.velocity != contracts::Vec3{})) return false;
        break;
    case BreedOrigin::mobile:
    case BreedOrigin::walking_born:
    case BreedOrigin::wild_cow:
    case BreedOrigin::cage_cow:
    case BreedOrigin::egg_cow:
        if (e.kind != EntityKind::cow || p.no_gravity != floating || p.timers.age < 0) return false;
        break;
    case BreedOrigin::walking_flock:
    case BreedOrigin::flock_born:
    case BreedOrigin::wild_flock:
    case BreedOrigin::cage_flock:
    case BreedOrigin::egg_flock:
        if (e.kind == EntityKind::cow || p.no_gravity != floating || p.timers.age < 0) return false;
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
    Loss magic;
};

void apply_health(Entity& body, float remaining, float last) {
    // An accepted hit still replaces a restored display or a snowball
    // wound when Resistance prevents the entire health loss.
    if (remaining <= body.animal_health()) {
        body.animal().snow_contact.reset();
        body.animal().restored_hurt = 0;
    }
    if (!body.set_animal_health(std::max(0.f, remaining), last))
        throw std::logic_error("invalid animal health transition");
}

void publish_animal_extra(Entity& out, const Entity& source) {
    if (out.animal_fractions() != source.animal_fractions() || out.animal_effects() != source.animal_effects()) {
        const bool ok = source.animal().injury.active()
            ? out.set_animal_extra(source.animal_fractions(), source.animal_effects())
            : out.set_splash_effects(source.animal_effects());
        if (!ok) throw std::logic_error("invalid animal health or effect transfer");
    }
    detail::remember_impact(out, source.animal_effect_profile().high_hit);
}

void apply_ammunition(RuleContext& ctx, Entity& victim, const contracts::ItemStack& stack) {
    if (stack.empty() || victim.animal().injury.dead(victim.kind)) return;
    const auto* data = ctx.data();
    if (!data || !data->arrow_effects_of) return;
    const auto patch = data->arrow_effects_of(stack);
    if (!patch || patch->effects.empty()) return;
    LivingState list;
    list.effects = victim.animal_effects();
    for (const auto& [id, level] : patch->effects) living::give(list, id, level);
    if (!victim.set_animal_effects(std::move(list.effects))) throw std::logic_error("invalid arrow effects");
}

// Share the hidden-level
// rules and pulse cadence, without using player-specific health caps.
void advance_effects(Entity& body, ArrowTurn& turn) {
    if (body.animal_effects().empty()) return;
    auto list = body.animal_effects();
    auto& p = body.animal();
    auto& wound = p.injury;
    const auto limit = static_cast<float>(AnimalInjury::maximum(body.kind));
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
                if (hp < limit) apply_health(body, std::min(limit, hp + heal), body.animal_last_hit());
            } else if (harm > prior && (prior || !wound.hurt_time)) {
                const auto source = it->id == 19 ? contracts::animal_arrow_event::wither :
                                    it->id == 6 ? contracts::animal_arrow_event::instant_damage : 0U;
                wound.landed = false;
                apply_health(body, hp - detail::animal_damage(body, harm - prior), std::min(limit, harm));
                turn.magic = {hp, body.animal_health(), prior != 0, source | detail::resistance_flag(body)};
                if (!prior) wound.hurt_time = 10;
                detail::remember_impact(body, harm);
                p.activity.cancel();
                p.food_follow = {};
                p.timers.in_love = p.timers.grazing = 0;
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
void advance_injury(Entity& body, bool exposed) {
    auto& wound = body.animal().injury;
    if (wound.dead(body.kind)) {
        ++wound.death_time;
    } else if (exposed && !wound.hurt_time) {
        const float hp = body.animal_health() - 4;
        wound.hurt_time = 10;
        if (hp <= 0) {
            wound.landed = false; // The lethal source is now the void.
            wound.death_time = 1;
        }
        apply_health(body, hp, hp <= 0 ? 0.f : body.animal_last_hit());
    }
    if (wound.hurt_time) --wound.hurt_time;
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
    const auto size = *dimensions(*animal_species(body.kind), body.animal().timers.age);
    auto end = body.position;
    const bool grounded = detail::move_entity(ctx, end, v, size.width, size.height);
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

bool move_calf(RuleContext& ctx, Entity& body) {
    if (body.animal().activity.origin != CowOrigin::born) return true;
    const float drag = body.on_ground ? 0.91F * detail::slipperiness(ctx.block(
        contracts::block_of(body.position).relative(contracts::Direction::down))) : 0.91F;
    auto trim = [](double& v) { if (std::abs(v) < 0.003) v = 0; };
    trim(body.velocity.x);
    trim(body.velocity.y);
    trim(body.velocity.z);
    const auto size = *dimensions(*animal_species(body.kind), body.animal().timers.age);
    contracts::Vec3 moved;
    body.on_ground = detail::move_entity(ctx, body.position, body.velocity, size.width, size.height, nullptr, &moved);
    if (body.on_ground) body.fall_distance = 0;
    else if (moved.y < 0) {
        body.fall_distance += static_cast<float>(-moved.y);
        if (ctx.bundle().rules->falls == contracts::FallDistance::before_landing)
            body.fall_distance = static_cast<float>(body.fall_distance);
    }
    body.velocity.x *= drag;
    body.velocity.z *= drag;
    body.velocity.y = (body.velocity.y - (body.animal().no_gravity ? 0. : 0.08)) * 0.98F;
    if (body.kind == EntityKind::chicken && !body.on_ground && body.velocity.y < 0) body.velocity.y *= 0.6;
    return valid_velocity(body.velocity) && contracts::within_border(body.position) &&
           valid_animal_height(body, ctx.world()) &&
           ctx.chunk_generation(contracts::chunk_of(contracts::block_of(body.position))).has_value();
}

void spawn_family(RuleContext& ctx, const Birth& birth, EntityId parent) {
    const auto calf = ctx.spawn_entity(birth.calf);
    if (ctx.bundle().rules->id == contracts::portal_rules)
        ctx.record(TraceKind::animal_bred, contracts::block_of(birth.calf.position),
                   parent.value, calf.value, birth.partner.value);
    detail::record_spawn(ctx, calf, *ctx.peek_entity(calf));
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
void land(RuleContext& ctx, Entity& body, contracts::Vec3 start, AnimalPayload& next) {
    if (!body.on_ground || body.kind == EntityKind::chicken || next.no_gravity ||
        next.injury.hurt_time || next.injury.dead(body.kind) || ctx.bundle().rules->id != contracts::portal_rules)
        return;
    const auto& prior = *ctx.peek_entity(body.id);
    if (prior.on_ground || !prior.fall_distance) return;
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    double distance = prior.fall_distance;
    if (last && start.y > body.position.y) distance += static_cast<float>(start.y - body.position.y);
    // Observed four-block impacts on the newer server retain a double
    // sum just below four, but still cost one point after rounding.
    const auto safe = AnimalMotionEffects::read(body.animal_effects(), body.animal_effect_profile().detached).safe_fall_distance();
    const auto points = detail::fall_points(static_cast<float>(distance), safe, last);
    if (points <= 0 || body.position.y != std::floor(body.position.y) ||
        !dry_surface(ctx.block(contracts::block_of(body.position).relative(contracts::Direction::down))))
        return;
    auto& wound = body.animal().injury;
    wound.hurt_time = 10;
    wound.landed = true;
    apply_health(body, body.animal_health() - detail::animal_damage(body, static_cast<float>(points)), 0);
    next.injury = wound;
    next.snow_contact.reset();
    if (wound.dead(body.kind)) {
        next.activity.cancel();
        next.timers.grazing = 0;
        next.food_follow = {};
    }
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
publish_turn(RuleContext& ctx, const Entity& self, contracts::Vec3 start, const CowUpdate& next,
             const ArrowTurn& effects, unsigned drops = 0) {
    const auto id = self.id;
    const unsigned family = next.birth ? (next.birth->orb ? 2U : 1U) : 0U;
    const unsigned count = family + static_cast<unsigned>(next.laid_egg) + drops;
    if (count && (!ctx.final_ids() || !ctx.can_spawn_linked(count))) return std::unexpected(CowError::exhausted);
    landing_particles(ctx, self);
    // Movement and linked-spawn preflight may decline the turn. Announce
    // committed contacts before any family or death drops in this root.
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        const auto& old = *ctx.peek_entity(id);
        const auto report = [&](TraceKind kind, ArrowTurn::Loss change) {
            if (!change.before) return;
            detail::arrow_sound_origin(ctx, old, start, change.after == 0, change.guarded, change.source);
            ctx.record(kind, contracts::block_of(start), id.value,
                       contracts::encode_animal_health(change.after), contracts::encode_animal_health(change.before));
        };
        report(TraceKind::animal_magic_hurt, effects.magic);
        const auto before = old.animal_health();
        const auto after = self.animal_health();
        const bool landing = next.after.injury.landed && next.after.injury.hurt_time == 10;
        const bool resisted = landing && !old.on_ground && self.on_ground && old.fall_distance > 0 &&
                              after == before && detail::resistance_flag(self);
        if ((after < before || resisted) && !effects.magic.before) {
            ctx.record(landing ? TraceKind::animal_fall_hurt : TraceKind::animal_void_hurt,
                       contracts::block_of(landing ? self.position : start), id.value,
                       resisted ? detail::fall_health(self, after) : contracts::encode_animal_health(after),
                       contracts::encode_animal_health(before));
        }
    }
    if (next.birth) {
        const auto& birth = *next.birth;
        // The serial root admits no other spawns between preflight and
        // these assignments. Refetch both parents after publishing births.
        spawn_family(ctx, birth, id);
        ctx.entity(birth.partner)->animal() = birth.partner_after;
    }
    if (next.laid_egg) detail::lay_egg(ctx, self.position, next.own_random, next.after.variant);
    if (self.position != start) ctx.relocate_entity(id, self.position);
    auto& active = *ctx.entity(id);
    active.animal() = next.after;
    publish_animal_extra(active, self);
    active.own_random = next.own_random;
    active.velocity = self.velocity;
    active.on_ground = self.on_ground;
    active.fall_distance = self.fall_distance;
    active.last_tick = ctx.now();
    ++active.tick_count;
    return {};
}

// Only unburned natural deaths of the supported adult animals. The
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

struct DeathDrops {
    RandomSequence sequence;
    std::array<contracts::ItemStack, 2> stacks{};
    unsigned count{};
};

std::optional<DeathDrops> prepare_drops(RuleContext& ctx, EntityKind kind, const AnimalPayload& victim,
                                        const RandomSequence* continuation = nullptr) {
    const auto& table = death_loot(kind);
    const auto rolls = continuation ? std::optional{*continuation} : ctx.preview_random_sequence(table.id, table.hash);
    if (!rolls) return {};
    DeathDrops drops{*rolls};
    for (const auto& pool : table.pools) {
        if (pool.item == items::white_wool && victim.sheared) continue;
        const auto amount = pool.minimum == pool.maximum ? pool.minimum :
                            pool.minimum + drops.sequence.next_int(pool.maximum - pool.minimum + 1);
        if (amount) {
            const auto item = pool.item == items::white_wool ? wool::items_by_color.at(victim.wool_color) :
                              victim.timers.arrow_fire ? cooked(pool.item) : pool.item;
            drops.stacks[drops.count++] = {item, static_cast<std::uint8_t>(amount)};
        }
    }
    return drops;
}

void emit_drops(RuleContext& ctx, const Entity& body, contracts::Vec3 position, const DeathDrops& drops) {
    const auto& table = death_loot(body.kind);
    ctx.random_sequence(table.id, table.hash) = drops.sequence;
    // Observed launch ranges do not identify the seed. Use a local
    // reproducible stream, independent of the loot and level streams.
    auto launch = LevelRandom::from_state(body.own_random);
    for (unsigned i = 0; i < drops.count; ++i) {
        Entity drop;
        drop.position = position;
        drop.item().stack = drops.stacks[i];
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        drop.velocity = {launch.next_double() * 0.2 - 0.1, 0.2, launch.next_double() * 0.2 - 0.1};
        detail::keep_random(drop, launch);
        detail::record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
}

std::expected<void, CowError>
commit_turn(RuleContext& ctx, Entity& body, contracts::Vec3 start, CowUpdate& next, const ArrowTurn& effects) {
    land(ctx, body, start, next.after);
    const bool rewarded = next.after.player_credit != 0;
    if (next.after.injury.dead(body.kind)) next.after.player_credit = 0;
    // The instant of death differs by source. Check the opening record,
    // so a recovered fatal landing at death time zero cannot roll twice.
    if (!next.after.injury.dead(body.kind) || ctx.peek_entity(body.id)->animal().injury.dead(body.kind) ||
        next.after.timers.age < 0 || !ctx.game_rule("doMobLoot"))
        return publish_turn(ctx, body, start, next, effects);

    const auto drops = prepare_drops(ctx, body.kind, next.after);
    if (!drops) return std::unexpected(CowError::unsupported);
    const unsigned reserve = drops->count + (rewarded ? 2 : 0);
    if (auto result = publish_turn(ctx, body, start, next, effects, reserve); !result) return result;
    const auto at = next.after.injury.landed ? body.position : start;
    emit_drops(ctx, body, at, *drops);
    if (rewarded) detail::award_experience(ctx, at, 1 + ctx.random_int(3));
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
    std::optional<DeathDrops> loot;
};

using contracts::ErrorCode;

// Work on owned copies. In particular a failed secondary target, a
// missing UUID or exhausted sequence must not consume the primary hit.
contracts::Result<MeleeTarget> melee_target(const Entity& target, const PlayerInventory& attacker,
                                           float amount, std::uint64_t flags, bool modern) {
    const auto& actor = *attacker.avatar;
    namespace hit = contracts::strike;
    auto body = target;
    const bool mite = body.kind == EntityKind::endermite;
    const auto hp = mite ? body.endermite().health : body.animal_health();
    const auto species = animal_species(body.kind).value_or(contracts::AnimalSpecies{});
    contracts::AnimalStrike event{body.id, species, !mite && body.animal().timers.age < 0, hp, hp, flags, body.position};
    if (!std::isfinite(amount) || amount <= 0) return std::unexpected(ErrorCode::unsupported);
    const bool protected_hit = mite ? body.endermite().hurt_time != 0 : body.animal().injury.hurt_time != 0;
    const float prior = protected_hit ? detail::prior_impact(body) : 0.f;
    if (protected_hit && ((!prior && !mite) || amount <= prior)) return MeleeTarget{body, event, {}};
    bool fresh = !protected_hit;
    if (mite) {
        auto& m = body.endermite();
        const auto impact = std::min(amount, 8.f);
        m.health = event.after = std::max(0.f, hp - detail::animal_damage(body, amount - prior));
        m.player_credit = m.health ? player_credit_ticks : 0;
        if (fresh) detail::begin_endermite_hurt(m);
        if (!m.health) m.activity = {.arrow_fire = m.activity.arrow_fire};
        m.activity.last_hit = impact;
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
    }
    event.flags |= hit::hit;
    if (detail::resistance_flag(target)) event.flags |= hit::resisted;
    event.flags |= static_cast<std::uint64_t>(damage::damage_indicators(event.before - event.after)) << 32;
    if (!event.after) event.flags |= hit::killed;
    const auto yaw = actor.yaw * std::numbers::pi / 180;
    const auto push = [&](double force, double x, double z) {
        const auto v = body.velocity;
        const auto next = damage::knock({v.x, v.y, v.z}, force, x, z, body.on_ground);
        body.velocity = {next.x, next.y, next.z};
    };
    if ((flags & hit::secondary) && !modern) push(0.4f, -std::sin(yaw), std::cos(yaw));
    if (fresh) {
        event.flags |= hit::fresh;
        push(0.4f, body.position.x - actor.position.x, body.position.z - actor.position.z);
    }
    if ((flags & hit::secondary) && modern) push(0.4f, -std::sin(yaw), std::cos(yaw));
    if (flags & hit::sprint) {
        push(0.5, -std::sin(yaw), std::cos(yaw));
        event.flags |= hit::knockback;
    }
    detail::remember_impact(body, amount);
    detail::remember_attacker(body, attacker.player, modern);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return std::unexpected(ErrorCode::unsupported);
    return MeleeTarget{body, event, {}};
}
} // namespace

contracts::Result<bool> strike_animals(RuleContext& ctx, const PlayerInventory& attacker, const Entity& target,
                                       std::uint64_t admission, Melee blow) {
    namespace hit = contracts::strike;
    const bool modern = ctx.bundle().protocol >= 772;
    const auto& actor = *attacker.avatar;
    auto first = melee_target(target, attacker, blow.amount, blow.flags, modern);
    if (!first) return std::unexpected(first.error());
    std::vector<MeleeTarget> victims;
    victims.push_back(std::move(*first));
    const bool applied = victims.front().event.flags & hit::hit;
    if (applied && (blow.flags & hit::sweep)) {
        const auto area = detail::entity_box(target).inflate(1, 0.25, 1);
        for (const auto id : detail::entities_intersecting(ctx, area)) {
            if (id == target.id) continue;
            const auto* other = ctx.peek_entity(id);
            if (!other || !melee_candidate(*other, ctx.bundle(), ctx.dimension())) continue;
            const auto dx = other->position.x - actor.position.x, dy = other->position.y - actor.position.y;
            const auto dz = other->position.z - actor.position.z;
            if (dx * dx + dy * dy + dz * dz >= 9) continue;
            auto next = melee_target(*other, attacker, blow.sweep_amount, hit::secondary, modern);
            if (!next) return std::unexpected(next.error());
            victims.push_back(std::move(*next));
        }
    }
    unsigned reserve = 0;
    const bool drops = ctx.game_rule("doMobLoot");
    if (drops) {
        // Advance each victim species' named sequence in encounter order.
        // Only this local preview advances until all births are feasible.
        constexpr auto species_count = static_cast<unsigned>(contracts::AnimalSpecies::pig) + 1;
        std::array<const RandomSequence*, species_count> previous{};
        for (auto& v : victims) {
            if (!(v.event.flags & hit::killed) || v.event.baby) continue;
            if (v.body.kind == EntityKind::endermite) {
                ++reserve; // One three-point orb, with no item rolls.
                continue;
            }
            auto& prior = previous[static_cast<unsigned>(v.event.species)];
            v.loot = prepare_drops(ctx, v.body.kind, v.body.animal(), prior);
            if (!v.loot) return std::unexpected(ErrorCode::not_usable);
            prior = &v.loot->sequence;
            // One to three XP can require two one-point orbs. A merge
            // with an existing orb can only lower the reservation.
            reserve += v.loot->count + 2;
        }
    }
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve)))
        return std::unexpected(ErrorCode::not_usable);

    for (const auto& v : victims) {
        const auto& e = v.event;
        const bool mite = v.body.kind == EntityKind::endermite;
        if (e.flags & hit::hit) {
            auto& active = *ctx.entity(e.target);
            if (mite) {
                active.endermite() = v.body.endermite();
                detail::remember_impact(active, v.body.animal_effect_profile().high_hit);
                if (e.after && !active.endermite().traits.no_ai && survival_like(actor.game_mode)) {
                    auto& a = active.endermite().activity;
                    a.target = attacker.player;
                    a.unseen = a.search_delay = a.waypoint = 0;
                }
            } else {
                active.animal() = v.body.animal();
                publish_animal_extra(active, v.body);
            }
            detail::assign_attacker(active, v.body.animal_attacker());
            active.velocity = v.body.velocity;
        }
        const auto cell = contracts::block_of(e.feet);
        ctx.record(TraceKind::player_attack, contracts::block_of(actor.position), attacker.player.hi, attacker.player.lo, admission);
        ctx.record(mite ? TraceKind::endermite_hurt : TraceKind::animal_strike,
                   cell, e.target.value, e.health_bits(), e.result_bits());
        ctx.record(TraceKind::animal_strike_sound, cell, contracts::double_bits(e.feet.x),
                   contracts::double_bits(e.feet.y), contracts::double_bits(e.feet.z));
        if (e.flags & hit::hit) {
            // Preserve the actual impulse before this animal's own turn
            // moves the feet or damps its velocity.
            const auto speed = v.body.velocity;
            ctx.record(TraceKind::animal_strike_motion, cell, contracts::double_bits(speed.x),
                       contracts::double_bits(speed.y), contracts::double_bits(speed.z));
        }
        if (v.loot) {
            emit_drops(ctx, v.body, e.feet, *v.loot);
            detail::award_experience(ctx, e.feet, 1 + ctx.random_int(3));
        } else if (mite && drops && (e.flags & hit::killed)) {
            detail::award_experience(ctx, e.feet, 3);
        }
    }
    return applied;
}

bool accepts_arrow(const Entity& e) noexcept {
    if (e.kind == EntityKind::endermite)
        return e.matches_kind() && !e.returns && e.seeded && e.endermite().health > 0;
    if (!animal_species(e.kind) || e.returns || !e.matches_kind()) return false;
    return !e.animal().injury.dead(e.kind);
}

// A fresh contact sets a real protection window with no loss of health.
// Later projectiles still burst, including those stopped by this window.
void hit_snowball_animal(RuleContext& ctx, const Entity& ball, EntityId id, contracts::Vec3 impact) {
    const auto* victim = ctx.peek_entity(id);
    const auto& thrown = ball.kind == EntityKind::ender_pearl ? ball.ender_pearl().thrown :
                         ball.kind == EntityKind::egg ? ball.egg().thrown : ball.snowball().thrown;
    if (!victim || !accepts_arrow(*victim) || !thrown ||
        ctx.bundle().rules->id != contracts::portal_rules) return;
    if (victim->kind == EntityKind::endermite) {
        detail::hit_endermite(ctx, *victim, ball, thrown->owner, impact, 0);
        return;
    }
    auto body = *victim;
    auto& p = body.animal();
    if (p.injury.hurt_time || p.snow_contact.value_or(0)) return;
    const auto& v = body.velocity;
    const auto force = damage::knock({v.x, v.y, v.z}, 0.4f, ball.velocity.x, ball.velocity.z, body.on_ground);
    body.velocity = {force.x, force.y, force.z};
    p.snow_contact = 10;
    p.restored_hurt = 0;
    if (ctx.presence_of(thrown->owner)) {
        p.player_credit = player_credit_ticks;
        detail::remember_attacker(body, thrown->owner, ctx.bundle().protocol == 772);
    }
    p.activity.cancel();
    p.food_follow = {};
    p.timers.in_love = 0;
    p.timers.grazing = 0;
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return;
    const auto owner = thrown->owner;
    const auto source = ball.id;
    auto& live = *ctx.entity(id);
    live.animal() = p;
    detail::assign_attacker(live, body.animal_attacker());
    live.velocity = body.velocity;
    const auto health = contracts::encode_animal_health(body.animal_health());
    detail::arrow_sound_origin(ctx, body, body.position, false, false);
    ctx.record(TraceKind::player_arrow_source, contracts::block_of(impact), owner.hi, owner.lo, source.value);
    ctx.record(TraceKind::animal_snowball_hit, contracts::block_of(body.position), id.value, health, health);
}

namespace {
// Both indirect hits share the protected damage window, knockback
// and loot preflight. Only arrows carry fire, punch or ammunition.
bool hit_projectile(RuleContext& ctx, const Entity& projectile, EntityId id, contracts::Vec3 impact,
                    int damage, contracts::PlayerKey owner, const PlayerArrow* shot) {
    const auto* victim = ctx.peek_entity(id);
    if (!victim || !accepts_arrow(*victim) || damage <= 0 || ctx.bundle().rules->id != contracts::portal_rules ||
        (victim->has_breeding_activity() &&
         !breeding_host(victim->kind, victim->animal().activity.origin, ctx.dimension())))
        return false;
    if (victim->kind == EntityKind::endermite)
        return detail::hit_endermite(ctx, *victim, projectile, owner, impact, damage);
    auto body = *victim;
    auto& p = body.animal();
    auto& wound = p.injury;
    const int limit = static_cast<int>(AnimalInjury::maximum(body.kind));
    const auto before = body.animal_health();
    const auto resistance = detail::resistance_flag(body);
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
                 static_cast<float>(std::min(damage, limit)));
    if (shot) {
        if (projectile.arrow().fire > 0 && p.timers.arrow_fire < 100) p.timers.arrow_fire = 100;
        apply_ammunition(ctx, body, shot->projectile);
    }
    const auto v = projectile.velocity;
    const auto horizontal = std::hypot(v.x, v.z);
    if (!protected_hit) {
        wound.hurt_time = 10;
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
    const bool present = ctx.presence_of(owner).has_value();
    if (present) p.player_credit = player_credit_ticks;
    const bool rewarded = p.player_credit != 0;
    if (wound.dead(body.kind)) p.player_credit = 0;
    detail::remember_impact(body, static_cast<float>(damage));
    if (present) detail::remember_attacker(body, owner, ctx.bundle().protocol == 772);
    if (entity_payload_fault(body)) return false;
    std::optional<DeathDrops> drops;
    if (wound.dead(body.kind) && p.timers.age >= 0 && ctx.game_rule("doMobLoot")) {
        drops = prepare_drops(ctx, body.kind, p);
        if (!drops) return false;
        // Two points can form two separate one-point orbs.
        const unsigned reserve = drops->count + (rewarded ? 2 : 0);
        if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve))) return false;
    }
    // Damage belongs to this projectile root. The target keeps its
    // opening-list slot and its own timers still run at most once.
    auto& active = *ctx.entity(id);
    active.animal() = p;
    publish_animal_extra(active, body);
    detail::assign_attacker(active, body.animal_attacker());
    active.velocity = body.velocity;
    detail::arrow_sound_origin(ctx, body, body.position, wound.dead(body.kind), protected_hit, resistance);
    ctx.record(shot ? TraceKind::player_arrow_source : TraceKind::player_splash_source,
               contracts::block_of(impact), owner.hi, owner.lo, projectile.id.value);
    ctx.record(shot ? TraceKind::animal_arrow_hurt : TraceKind::animal_splash_hurt,
               contracts::block_of(body.position), id.value,
               contracts::encode_animal_health(body.animal_health()), contracts::encode_animal_health(before));
    if (drops) {
        emit_drops(ctx, body, body.position, *drops);
        if (rewarded) detail::award_experience(ctx, body.position, 1 + ctx.random_int(3));
    }
    return true;
}
} // namespace

bool hit_arrow_animal(RuleContext& ctx, const Entity& arrow, EntityId id, contracts::Vec3 impact, int damage) {
    const auto& shot = arrow.arrow().shot;
    return shot && hit_projectile(ctx, arrow, id, impact, damage, shot->owner, &*shot);
}

bool hit_splash_animal(RuleContext& ctx, const Entity& potion, EntityId id, int damage) {
    return hit_projectile(ctx, potion, id, potion.position, damage, potion.splash().thrown->owner, nullptr);
}

std::expected<void, CowError>
advance_breeding(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started) {
    const auto* previous = ctx.peek_entity(id);
    if (!previous || !eligible_record(*previous, previous->kind) || previous->last_tick >= ctx.now() || started >= ctx.now() ||
        !valid_animal_height(*previous, ctx.world())) return std::unexpected(CowError::invalid);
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
    if (brain.origin == BreedOrigin::born || brain.walking() || self.animal().fixed_motion() ||
        self.animal_traits().held_motion ||
        self.animal().timers.arrow_fire ||
        !self.animal_effects().empty()) {
        auto& wound = self.animal().injury;
        advance_injury(self, start.y < static_cast<double>(ctx.world().min_y) - 64);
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
        advance_effects(self, effects);
        if (self.animal().fixed_motion() || self.animal_traits().held_motion) move_fixed_victim(ctx, self);
        if (auto& timer = self.animal().snow_contact; timer) {
            if (*timer) --*timer;
            if (!*timer && (!self.animal().fixed_profile() || self.animal().fixed_wound() ||
                            self.velocity == contracts::Vec3{}))
                timer.reset();
        }
        if (wound.dead(self.kind)) {
            brain.cancel();
            self.animal().timers.grazing = 0;
            self.animal().food_follow = {};
            if (brain.walking()) coast_adult(ctx, self);
            else if (!move_calf(ctx, self)) return std::unexpected(CowError::unavailable);
            CowUpdate next{self.animal(), self.own_random};
            return commit_turn(ctx, self, start, next, effects);
        }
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
        // The controlled fixtures include separations up to eight blocks.
        // Query only loaded columns. Retain exact encounter order when a
        // larger group outgrows the allocation-free two-peer buffer.
        const auto p = contracts::block_of(start);
        for (auto candidate : ctx.entities_in_cells({p.x - 8, p.y, p.z - 8}, {p.x + 8, p.y, p.z + 8})) {
            if (candidate == id) continue;
            const auto* other = ctx.peek_entity(candidate);
            if (!other || other->kind != self.kind || other->returns ||
                other->animal().activity.walking() || other->position.y != start.y) continue;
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
    if (!move_calf(ctx, self)) return std::unexpected(CowError::unavailable);
    if (self.animal().timers.age == -1) self.position = detail::mature_position(ctx, self.position, *animal_species(self.kind));
    graze(ctx, self, start, *next, brain.next != BreedDecision::skip);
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

GroundView terrain_at(RuleContext& ctx) {
    return {ctx.world(), [&ctx](contracts::ChunkPos p) { return ctx.chunk_generation(p).has_value(); },
            [&ctx](contracts::BlockPos p) {
                const auto state = ctx.block(p);
                if (state.is_unloaded()) return GroundCell::unknown;
                if (state.is_air() || (ctx.bundle().rules->id == contracts::portal_rules && detail::is_plate(state.type())))
                    return GroundCell::open;
                if (dry_surface(state)) return GroundCell::solid;
                return GroundCell::barrier;
            }};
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
        body.fall_distance += static_cast<float>(drop);
        if (ctx.bundle().rules->falls == contracts::FallDistance::before_landing)
            body.fall_distance = static_cast<float>(body.fall_distance);
    }
}

void coast_adult(RuleContext& ctx, Entity& self) {
    // A missing floor stops a pursuit, not gravity. Unsupported material
    // or an unknown swept column still prevents speculative movement.
    const CowMotion motion{self.position, self.velocity, self.on_ground, self.animal().activity.yaw,
                           {}, {}, self.animal().no_gravity};
    const auto move = coast_cow(terrain_at(ctx), motion, *animal_species(self.kind));
    if (move) apply_motion(ctx, self, *move);
}

std::optional<contracts::Vec3> food_source(RuleContext& ctx, EntityKind kind, contracts::Vec3 feet) {
    const auto food = [kind](const contracts::ItemStack& stack) {
        return !stack.empty() && !stack.damage && stack.components.empty() &&
               detail::breeding_food(kind, stack.item) && stack.count <= items::max_stack(stack);
    };
    const auto step = food_step_height(*animal_species(kind));
    // Presence order is by key, which also resolves exact distance ties.
    std::optional<contracts::Vec3> nearest;
    double best = 64;
    for (const auto& seen : ctx.presences()) {
        if (seen.spectator || seen.held > 8 || !contracts::within_border(seen.position) ||
            seen.position.y != std::floor(seen.position.y)) continue;
        const double dy = seen.position.y - feet.y;
        if (std::abs(dy) > step) continue;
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
    const auto target = food_source(ctx, self.kind, feet);
    if (!target && decision) {
        // The turn noticing food removal is the first of 100 idle turns.
        if (f.active) f = {false, 99, 0};
        return false;
    }
    const auto species = *animal_species(self.kind);
    // Only an established pursuit may steer in flight. A newly spawned
    // actor or one that lost the target must first find support again.
    if ((!self.on_ground || feet.y != std::floor(feet.y)) && (!f.active || !food_step_height(species))) {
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
    const auto terrain = terrain_at(ctx);
    const CowMotion motion{feet, self.velocity, self.on_ground, next.activity.yaw, waypoint,
                           AnimalMotionEffects::read(self.animal_effects(), self.animal_effect_profile().detached),
                           self.animal().no_gravity};
    const auto move = follow_food(terrain, motion, goal, input, species);
    if (!move || !has_walking_floor(terrain, move->position, species)) {
        f = {};
        return false;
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

std::expected<void, CowError>
advance_walking_adult(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started, const ArrowTurn& effects) {
    auto& animal = self.animal();
    // Reproductive cooldown blocks another meal. It does not prevent
    // adult cows and sheep from following wheat, even when a willing
    // adult is still looking for a partner.
    const bool follows_wheat = self.kind == EntityKind::cow || self.kind == EntityKind::sheep;
    const bool eligible = follows_wheat ? animal.timers.age >= 0 : !animal.timers.age && !animal.timers.in_love;
    if (self.last_tick <= started || !eligible) animal.food_follow = {};
    const auto& brain = self.animal().activity;
    const auto v = self.velocity;
    if (self.animal().timers.in_love || brain.target != entity::Uuid{}) {
        if (std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}) <= 1) {
            // Use the current turn's injury countdown, not the pre-turn record.
            const auto active = pursue(ctx, self, slot, started, stored_steering(self), effects);
            if (active) return {};
            // Unsupported terrain or a lost mate ends the leg. Corrupt
            // records and exhausted identities are never idle turns.
            if (active.error() != CowError::unsupported && active.error() != CowError::unavailable)
                return std::unexpected(active.error());
        }
    }

    CowUpdate idle{self.animal(), self.own_random};
    if (self.last_tick <= started) idle.after.activity.restart();
    const bool decision = evaluate(idle.after.activity, slot);
    const auto finished = finish_turn(idle, {}, Pairing{}, ctx.data());
    if (!finished) return std::unexpected(finished.error());
    const auto start = self.position;
    if (!eligible || !approach_food(ctx, self, idle.after, decision))
        coast_adult(ctx, self);
    graze(ctx, self, start, idle, decision);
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
    const auto terrain = terrain_at(ctx);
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
                         AnimalMotionEffects::read(self.animal_effects(), self.animal_effect_profile().detached),
                         self.animal().no_gravity};
    const auto input = bundle.protocol == 769 ? WalkingInput::damped : WalkingInput::direct;
    const auto move = plan_cow_approach(terrain, pose(self), peers, body, prior, turn, input);
    if (!move) {
        if (move.error() == NavigationError::invalid) return std::unexpected(CowError::invalid);
        return std::unexpected(move.error() == NavigationError::unavailable ? CowError::unavailable : CowError::unsupported);
    }
    if (!move->path || move->path == PathEnd::incomplete) return std::unexpected(CowError::unavailable);
    if (*move->path == PathEnd::exhausted ||
        (move->motion.position.y != self.position.y &&
         (!persistent || self.kind != EntityKind::cow || peers.size() != 1 || !peers.front().timers.no_ai)))
        return std::unexpected(CowError::unsupported);
    if (!has_walking_floor(terrain, move->motion.position, species)) return std::unexpected(CowError::unavailable);
    // Only a selected courtship route replaces the wheat waypoint.
    next.after.food_follow = {};
    const auto finished = finish_turn(next, others, move->pairing, ctx.data());
    if (!finished) return std::unexpected(finished.error());
    if (next.birth) {
        if (!move->calf_velocity) return std::unexpected(CowError::invalid);
        next.birth->calf.velocity = *move->calf_velocity;
    }
    if (persistent && !remember(next.after.activity, move->motion))
        return std::unexpected(CowError::unsupported);
    const auto origin = self.position;
    apply_motion(ctx, self, move->motion);
    std::optional<contracts::EntityId> pushed;
    contracts::Vec3 peer_velocity{};
    if (persistent && !next.birth && others.size() == 1 &&
        others.front()->animal().activity.walking()) {
        const auto& peer = *others.front();
        const auto response = mobile_contact({ContactCow{pose(self), self.velocity, false, self.on_ground},
                                             ContactCow{pose(peer), peer.velocity, false, peer.on_ground}});
        if (!response) return std::unexpected(CowError::unsupported);
        self.velocity = response->at(0);
        if (peer.velocity != response->at(1)) {
            pushed = peer.id;
            peer_velocity = response->at(1);
        }
    }
    auto commit = commit_turn(ctx, self, origin, next, effects);
    if (!commit) return std::unexpected(commit.error());
    // The peer keeps its exact opening slot, decision, timers and last
    // tick. Only the velocity is visible to its later displacement.
    if (pushed) ctx.entity(*pushed)->velocity = peer_velocity;
    if (persistent) return stored_steering(*ctx.peek_entity(id));
    return CowSteering{self.uuid, next.after.activity.target, ctx.now(), move->motion.yaw, move->motion.waypoint};
}

} // namespace
// Lava sets the fire clock even when a stronger wound or resistance
// prevents damage. Its impact follows the ordinary opening burn tick.
void check_cauldron(RuleContext& ctx, EntityId id, contracts::Vec3 opening) {
    const auto& moved = *ctx.peek_entity(id);
    const bool mite = moved.kind == EntityKind::endermite;
    const auto timer = [mite](auto& e) -> auto& {
        return mite ? e.endermite().activity.arrow_fire : e.animal().timers.arrow_fire;
    };
    const auto contact = detail::cauldron_contact(ctx, detail::entity_box(moved), timer(moved) != 0, true, opening);
    if (!contact.in_lava && !contact.extinguished) return;
    auto& active = *ctx.entity(id);
    auto& fire = timer(active);
    if (contact.extinguished) {
        fire = 0;
        using contracts::cauldron_event::Action;
        const auto what = mite ? Action::hostile_extinguished : Action::neutral_extinguished;
        ctx.record(TraceKind::cauldron_contact, contracts::block_of(active.position), id.value, 0,
                   contracts::cauldron_event::payload(what, active.position));
    }
    if (!contact.in_lava) return;
    if (!fire) {
        using contracts::cauldron_event::Action;
        ctx.record(TraceKind::cauldron_contact, contracts::block_of(active.position), id.value, 0,
                   contracts::cauldron_event::payload(Action::creature_ignited, active.position));
    }
    fire = std::max<std::uint16_t>(fire, 300);
    lava_hurt(ctx, id);
}

namespace {
void expose(RuleContext& ctx, EntityId id, TraceKind type, float points, bool heat, std::uint32_t source = 0) {
    auto& active = *ctx.entity(id);
    const bool mite = active.kind == EntityKind::endermite;
    const auto hp = mite ? active.endermite().health : active.animal_health();
    if (!hp) return;
    if (heat) {
        const auto& effects = active.animal_effects();
        static const auto immune = effects::id("fire_resistance").value();
        if (std::ranges::find(effects, immune, &effects::Effect::id) != effects.end()) return;
    }
    const auto window = mite ? active.endermite().hurt_time :
        active.animal().snow_contact.value_or(active.animal().injury.hurt_time);
    const float prior = !window || (!mite && active.animal().snow_contact) ? 0.f : detail::prior_impact(active);
    if (prior >= points || (!mite && window && !prior && !active.animal().snow_contact)) return;
    const auto after = std::max(0.f, hp - detail::animal_damage(active, points - prior));
    const bool drops = !after && ctx.game_rule("doMobLoot") && (mite || active.animal().timers.age >= 0);
    const bool rewarded = drops && (mite ? active.endermite().player_credit : active.animal().player_credit);
    auto body = active;
    std::optional<DeathDrops> loot;
    if (mite) {
        auto& m = body.endermite();
        m.health = after;
        if (!window) detail::begin_endermite_hurt(m);
        if (!after) {
            m.player_credit = 0;
            m.activity = {.arrow_fire = m.activity.arrow_fire};
        }
        m.activity.last_hit = points;
    } else {
        auto& p = body.animal();
        p.injury.landed = false;
        p.injury.hurt_time = window ? window : 10;
        apply_health(body, after, points);
        p.activity.cancel();
        p.food_follow = {};
        p.timers.in_love = p.timers.grazing = 0;
        if (!after) p.player_credit = 0;
        if (drops) {
            loot = prepare_drops(ctx, body.kind, p);
            if (!loot) throw std::invalid_argument("missing animal loot sequence");
        }
    }
    const unsigned reserve = (loot ? loot->count : 0) + (rewarded ? mite ? 1 : 2 : 0);
    if (reserve && (!ctx.final_ids() || !ctx.can_spawn_linked(reserve)))
        throw std::overflow_error("cannot reserve environmental drops");
    if (entity_payload_fault(body)) throw std::logic_error("invalid animal environmental injury");
    if (mite) active.endermite() = body.endermite();
    else {
        active.animal() = body.animal();
        publish_animal_extra(active, body);
    }
    detail::arrow_sound_origin(ctx, body, body.position, !after, window != 0, detail::resistance_flag(body) | source);
    ctx.record(type, contracts::block_of(body.position), id.value,
               contracts::encode_animal_health(after), contracts::encode_animal_health(hp));
    if (loot) emit_drops(ctx, body, body.position, *loot);
    if (rewarded) detail::award_experience(ctx, body.position, mite ? 3 : 1 + ctx.random_int(3));
}

} // namespace

void hit_environment(RuleContext& ctx, EntityId id, contracts::animal_arrow_event::Environment cause) {
    using contracts::animal_arrow_event::Environment;
    expose(ctx, id, TraceKind::animal_environment_hurt, cause == Environment::drown ? 2.f : 1.f,
           cause == Environment::hot_floor, contracts::animal_arrow_event::environment_flags(cause));
}

void burn_creature(RuleContext& ctx, EntityId id) {
    expose(ctx, id, TraceKind::animal_arrow_burn, 1.f, true);
}

void lava_hurt(RuleContext& ctx, EntityId id) {
    expose(ctx, id, TraceKind::animal_lava_hurt, 4.f, true);
}

} // namespace circuit::gameplay::animal
