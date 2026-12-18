// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/animal_bounds.hpp>
#include "cow_breeding.hpp"
#include "cow_navigation.hpp"
#include "cow_contact.hpp"
#include "cow_group.hpp"
#include "animal_internal.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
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
constexpr auto cow_species = contracts::AnimalSpecies::cow;

BreedCandidate pose(const Entity& e) {
    return {e.uuid, e.position, e.animal().timers, *animal_species(e.kind)};
}

bool eligible_record(const Entity& e, EntityKind kind = EntityKind::cow) {
    if (e.kind != kind || !animal_species(kind) || !e.matches_kind() || e.returns || !e.id.value ||
        e.uuid == entity::Uuid{} || !contracts::within_border(e.position)) return false;
    return e.animal().activity.origin == CowOrigin::stationary ? !entity_payload_fault(e) :
           valid_breeding_activity(e, e.animal());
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
    owner.timers.age = cooldown;
    owner.activity.cancel();
}

void calve(CowUpdate& result, const Entity& other, const Calving& event) {
    auto& birth = result.birth.emplace();
    birth.partner = other.id;
    birth.partner_after = other.animal();
    reset_parents(result.after, event.cooldown);
    reset_parents(birth.partner_after, event.cooldown);
    birth.calf.set_kind(other.kind);
    birth.calf.position = event.position;
    birth.calf.animal().timers = event.calf;
    birth.calf.animal().activity.origin = BreedOrigin::born;
    // Use a fresh timer, never a parent's remaining countdown. The draw
    // order relative to the orb and a due egg is Circuit's replay policy.
    if (other.kind == EntityKind::chicken)
        birth.calf.animal().timers.egg_lay_time = renew_egg_timer(result.own_random);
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
finish_turn(CowUpdate& result, std::span<const Entity* const> others, const Pairing& outcome) {
    auto& brain = result.after.activity;
    brain.cancel();
    if (const auto* pursuit = std::get_if<Courtship>(&outcome)) {
        brain.target = pursuit->target;
        brain.elapsed = pursuit->elapsed;
    } else if (const auto* event = std::get_if<Calving>(&outcome)) {
        const auto mate = std::ranges::find_if(others, [&](const auto* other) { return other->uuid == event->target; });
        if (mate == others.end()) return std::unexpected(CowError::unavailable);
        calve(result, **mate, *event);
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

bool valid_breeding_activity(const EntityHeader& e, const AnimalPayload& p) noexcept {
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
    if (p.timers.arrow_fire > 100 || (p.timers.arrow_fire && !p.injury.damage && !p.injury.recovered)) return false;
    if (!p.valid_chicken_data(e.kind) || !p.injury.valid(e.kind)) return false;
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
        if (!p.no_gravity || e.fall_distance || p.timers.age < 0 ||
            (!p.fixed_motion() && e.velocity != contracts::Vec3{})) return false;
        break;
    case BreedOrigin::mobile:
    case BreedOrigin::walking_born:
    case BreedOrigin::wild_cow:
    case BreedOrigin::cage_cow:
        if (e.kind != EntityKind::cow || p.no_gravity || p.timers.age < 0) return false;
        break;
    case BreedOrigin::walking_flock:
    case BreedOrigin::flock_born:
    case BreedOrigin::wild_flock:
    case BreedOrigin::cage_flock:
        if (e.kind == EntityKind::cow || p.no_gravity || p.timers.age < 0) return false;
        break;
    case BreedOrigin::born:
        if (p.no_gravity) return false;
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
plan_breed_turn(const Entity& self, std::span<const Entity* const> others, std::uint64_t slot, bool do_mob_loot) {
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
    const auto finished = finish_turn(result, others, *outcome);
    if (!finished) return std::unexpected(finished.error());
    return result;
}

namespace {
// A hit is tested at the opening position. The cooldown counts down
// even outside the hazard. A dying body keeps moving for nineteen turns
// but neither ages nor takes part in mate selection during that time.
void advance_injury(AnimalInjury& wound, EntityKind kind, bool exposed) noexcept {
    if (wound.death_time) {
        ++wound.death_time;
    } else if (exposed && !wound.hurt_time) {
        const auto limit = AnimalInjury::maximum(kind);
        wound.damage = static_cast<std::uint8_t>(std::min(limit, wound.damage + 4U));
        wound.hurt_time = 10;
        if (wound.damage == limit) wound.death_time = 1;
    }
    if (wound.hurt_time) --wound.hurt_time;
}

// The measured profile is a flat stone surface. This part advances
// momentum and collision, without choosing a wandering destination.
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
    body.velocity.y = (body.velocity.y - 0.08) * 0.98F;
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

std::expected<void, CowError>
commit_turn(RuleContext& ctx, const Entity& self, contracts::Vec3 start, const CowUpdate& next) {
    const auto id = self.id;
    const unsigned family = next.birth ? (next.birth->orb ? 2U : 1U) : 0U;
    const unsigned count = family + static_cast<unsigned>(next.laid_egg);
    if (count && (!ctx.final_ids() || !ctx.can_spawn_linked(count))) return std::unexpected(CowError::exhausted);
    // Movement and linked-spawn preflight may decline the turn. Announce
    // only a committed loss, before any family or death drops in this root.
    const auto damage = next.after.injury.damage;
    if (damage && ctx.bundle().rules->id == contracts::portal_rules) {
        const auto before = ctx.peek_entity(id)->animal().injury.damage;
        const auto limit = AnimalInjury::maximum(self.kind);
        if (damage > before)
            ctx.record(TraceKind::animal_void_hurt, contracts::block_of(start), id.value,
                       limit - damage, limit - before);
    }
    if (next.birth) {
        const auto& birth = *next.birth;
        // The serial root admits no other spawns between preflight and
        // these assignments. Refetch both parents after publishing births.
        spawn_family(ctx, birth, id);
        ctx.entity(birth.partner)->animal() = birth.partner_after;
    }
    if (next.laid_egg) detail::lay_egg(ctx, self.position, next.own_random);
    if (self.position != start) ctx.relocate_entity(id, self.position);
    auto& active = *ctx.entity(id);
    active.animal() = next.after;
    active.own_random = next.own_random;
    active.velocity = self.velocity;
    active.on_ground = self.on_ground;
    active.fall_distance = self.fall_distance;
    active.last_tick = ctx.now();
    ++active.tick_count;
    return {};
}

// Only unburned natural deaths of the supported adult animals. The
// sheep profile is always white and unsheared. The two words for each
// sequence are the big-endian halves of MD5(id), as in loot_compiler.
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
    static const AnimalLoot cow{"minecraft:entities/cow", {0xf18d816fdfeb04d1ULL, 0xd0edefc7dbb80042ULL},
                                {{{items::leather, 0, 2}, {items::beef, 1, 3}}}};
    switch (kind) {
    case EntityKind::chicken: return chicken;
    case EntityKind::sheep: return sheep;
    case EntityKind::cow: return cow;
    default: throw std::logic_error("unsupported animal drops");
    }
}

std::expected<void, CowError> commit_death(RuleContext& ctx, const Entity& body, contracts::Vec3 start) {
    const CowUpdate next{body.animal(), body.own_random};
    if (next.after.injury.death_time != 1 || next.after.timers.age < 0 || !ctx.game_rule("doMobLoot"))
        return commit_turn(ctx, body, start, next);

    const auto& table = death_loot(body.kind);
    auto rolls = ctx.preview_random_sequence(table.id, table.hash);
    if (!rolls) return std::unexpected(CowError::unsupported);
    std::array<contracts::ItemStack, 2> stacks{};
    unsigned count = 0;
    for (const auto& pool : table.pools) {
        const auto amount = pool.minimum == pool.maximum ? pool.minimum :
                            pool.minimum + rolls->next_int(pool.maximum - pool.minimum + 1);
        if (amount) stacks[count++] = {pool.item, static_cast<std::uint8_t>(amount)};
    }
    // A zero roll allocates no identity. Check the exact group before
    // advancing the sequence, committing a fatal injury or spawning items.
    if (!ctx.final_ids() || !ctx.can_spawn_linked(count)) return std::unexpected(CowError::exhausted);
    if (auto result = commit_turn(ctx, body, start, next); !result) return result;
    ctx.random_sequence(table.id, table.hash) = *rolls;

    // Observed launch ranges do not identify the seed. Use a local
    // reproducible stream, independent of the loot and level streams.
    auto launch = LevelRandom::from_state(body.own_random);
    for (unsigned i = 0; i < count; ++i) {
        Entity drop;
        drop.position = start;
        drop.item().stack = stacks[i];
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        drop.velocity = {launch.next_double() * 0.2 - 0.1, 0.2, launch.next_double() * 0.2 - 0.1};
        detail::keep_random(drop, launch);
        detail::record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
    return {};
}

CowSteering stored_steering(const Entity& e) {
    const auto& a = e.animal().activity;
    CowSteering result{e.uuid, a.target, e.last_tick, a.yaw};
    if (a.waypoint_code) {
        const auto p = contracts::block_of(e.position);
        const int index = a.waypoint_code - 1;
        result.waypoint = {p.x + index % 3 - 1, p.y, p.z + index / 3 - 1};
    }
    return result;
}

bool remember(CowActivity& brain, const CowMotion& motion) {
    brain.yaw = motion.yaw;
    brain.waypoint_code = 0;
    if (!motion.waypoint) return true;
    const auto p = contracts::block_of(motion.position);
    const auto point = *motion.waypoint;
    const auto dx = point.x - p.x, dz = point.z - p.z;
    // The persisted horizontal waypoint describes a level step only.
    // Re-plan each airborne turn, including after checkpoint recovery.
    if (motion.position.y != p.y) return true;
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1) return false;
    brain.waypoint_code = static_cast<std::uint8_t>((dz + 1) * 3 + (dx + 1) + 1);
    return brain.valid_steering(motion.position);
}

void coast_adult(RuleContext&, Entity&);
std::expected<CowSteering, CowError>
pursue(RuleContext&, Entity, std::uint64_t slot, contracts::Tick started, CowSteering);

std::expected<void, CowError>
advance_walking_adult(RuleContext&, Entity, std::uint64_t slot, contracts::Tick started);
} // namespace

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
        ctx.dimension() != contracts::DimensionId::overworld || !ctx.final_ids()))
        return std::unexpected(CowError::unsupported);
    if (!brain.walking() && self.last_tick <= started) brain.restart();
    if (brain.origin == BreedOrigin::born || brain.walking()) {
        auto& wound = self.animal().injury;
        advance_injury(wound, self.kind, start.y < static_cast<double>(ctx.world().min_y) - 64);
        if (wound.death_time == 20) {
            ctx.record(contracts::TraceKind::entity_removed, contracts::block_of(start), id.value,
                       static_cast<std::uint64_t>(RemovalReason::fell_out_of_world));
            ctx.remove_entity(id);
            return {};
        }
        if (wound.death_time) {
            brain.cancel();
            if (brain.walking()) coast_adult(ctx, self);
            else if (!move_calf(ctx, self)) return std::unexpected(CowError::unavailable);
            return commit_death(ctx, self, start);
        }
        if (brain.walking()) return advance_walking_adult(ctx, self, slot, started);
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
            if (other->animal().injury.death_time || other->animal().timers.age ||
                other->animal().timers.in_love <= 0) continue;
            if (count < local.size()) local[count++] = other;
            else {
                if (herd.empty()) herd.assign(local.begin(), local.end());
                herd.push_back(other);
            }
        }
    }
    const auto peers = herd.empty() ? std::span(local).first(count) : std::span(herd);
    const auto next = plan_breed_turn(self, peers, slot, ctx.game_rule("doMobLoot") != 0);
    if (!next) return std::unexpected(next.error());
    if (!move_calf(ctx, self)) return std::unexpected(CowError::unavailable);
    if (self.animal().timers.age == -1) self.position = detail::mature_position(ctx, self.position, *animal_species(self.kind));
    return commit_turn(ctx, self, start, *next);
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
                if (state.is_air()) return GroundCell::open;
                if (dry_surface(state)) return GroundCell::solid;
                return GroundCell::barrier;
            }};
}

std::expected<void, CowError> support_at(const GroundView& terrain, contracts::Vec3 position) {
    const std::array site{SpawnSite{cow_species, 0, position}};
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
    const auto move = coast_cow(terrain_at(ctx), {self.position, self.velocity, self.on_ground, self.animal().activity.yaw});
    if (move) apply_motion(ctx, self, *move);
}

std::expected<void, CowError>
advance_walking_adult(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started) {
    const auto& brain = self.animal().activity;
    const auto v = self.velocity;
    if (self.animal().timers.in_love || brain.target != entity::Uuid{}) {
        if (std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}) <= 1) {
            // Use the current turn's injury countdown, not the pre-turn record.
            const auto active = pursue(ctx, self, slot, started, stored_steering(self));
            if (active) return {};
            // Unsupported terrain or a lost mate ends the leg. Corrupt
            // records and exhausted identities are never idle turns.
            if (active.error() != CowError::unsupported && active.error() != CowError::unavailable)
                return std::unexpected(active.error());
        }
    }

    CowUpdate idle{self.animal(), self.own_random};
    if (self.last_tick <= started) idle.after.activity.restart();
    evaluate(idle.after.activity, slot);
    idle.after.activity.cancel();
    idle.after.timers = tick(idle.after.timers).value().timers;
    const auto start = self.position;
    coast_adult(ctx, self);
    return commit_turn(ctx, self, start, idle);
}
} // namespace

bool can_place_mobile_cow(RuleContext& ctx, contracts::Vec3 position) {
    return support_at(terrain_at(ctx), position).has_value();
}

std::expected<CowSteering, CowError>
advance_mobile_cow(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started, CowSteering steering) {
    const auto& bundle = ctx.bundle();
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772)) return std::unexpected(CowError::unsupported);
    const auto* previous = ctx.peek_entity(id);
    if (!previous || previous->id != id || previous->last_tick >= ctx.now() || started >= ctx.now() ||
        !matches_steering(*previous, steering, ctx.world()) || previous->animal().injury.death_time)
        return std::unexpected(CowError::invalid);
    return pursue(ctx, *previous, slot, started, steering);
}

namespace {
std::expected<CowSteering, CowError>
pursue(RuleContext& ctx, Entity self, std::uint64_t slot, contracts::Tick started, CowSteering steering) {
    const auto& bundle = ctx.bundle();
    const auto id = self.id;
    auto& activity = self.animal().activity;
    const bool persistent = activity.walking();
    if (self.last_tick <= started) {
        activity.restart();
        steering.waypoint.reset();
    }
    const auto terrain = terrain_at(ctx);
    if (!has_walking_floor(terrain, self.position)) return std::unexpected(CowError::unavailable);
    const auto start = contracts::block_of(self.position);
    std::vector<const Entity*> others;
    std::vector<Cow> peers;
    std::set<contracts::EntityId> ids;
    for (const auto key : ctx.entities_in_cells({start.x - 8, start.y - 5, start.z - 8},
                                               {start.x + 8, start.y + 5, start.z + 8})) {
        if (key == id) continue;
        const auto* other = ctx.peek_entity(key);
        if (!other || other->kind != EntityKind::cow || other->returns) continue;
        if (other->id != key || !eligible_record(*other)) return std::unexpected(CowError::invalid);
        if (!ids.insert(key).second) return std::unexpected(CowError::duplicate);
        if (other->animal().injury.death_time || other->animal().timers.age ||
            other->animal().timers.in_love <= 0) continue;
        // Support stationary mates and an isolated pair of walking adults.
        // Do not turn a zero-speed command or a calf into a mobile target.
        if (other->animal().activity.origin != CowOrigin::stationary &&
            !(persistent && other->animal().activity.walking()))
            return std::unexpected(CowError::unsupported);
        if (!persistent && other->position.y != self.position.y) return std::unexpected(CowError::unsupported);
        if (const auto ok = support_at(terrain, other->position); !ok) return std::unexpected(ok.error());
        peers.push_back(pose(*other));
        others.push_back(other);
    }
    if (peers.size() > 1 && std::ranges::any_of(peers, [](const Cow& peer) { return !peer.timers.no_ai; }))
        return std::unexpected(CowError::unsupported);
    CowUpdate next{self.animal(), self.own_random};
    std::optional<Courtship> prior;
    if (activity.target != entity::Uuid{}) prior = Courtship{activity.target, activity.elapsed};
    const CowTurn turn{evaluate(next.after.activity, slot), ctx.game_rule("doMobLoot") != 0};
    const CowMotion body{self.position, self.velocity, self.on_ground, steering.yaw, steering.waypoint};
    const auto input = bundle.protocol == 769 ? WalkingInput::damped : WalkingInput::direct;
    const auto move = plan_cow_approach(terrain, pose(self), peers, body, prior, turn, input);
    if (!move) {
        if (move.error() == NavigationError::invalid) return std::unexpected(CowError::invalid);
        return std::unexpected(move.error() == NavigationError::unavailable ? CowError::unavailable : CowError::unsupported);
    }
    if (!move->path || move->path == PathEnd::incomplete) return std::unexpected(CowError::unavailable);
    if (*move->path == PathEnd::exhausted ||
        (move->motion.position.y != self.position.y &&
         (!persistent || peers.size() != 1 || !peers.front().timers.no_ai)))
        return std::unexpected(CowError::unsupported);
    if (!has_walking_floor(terrain, move->motion.position)) return std::unexpected(CowError::unavailable);
    const auto finished = finish_turn(next, others, move->pairing);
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
    auto commit = commit_turn(ctx, self, origin, next);
    if (!commit) return std::unexpected(commit.error());
    // The peer keeps its exact opening slot, decision, timers and last
    // tick. Only the velocity is visible to its later displacement.
    if (pushed) ctx.entity(*pushed)->velocity = peer_velocity;
    if (persistent) return stored_steering(*ctx.peek_entity(id));
    return CowSteering{self.uuid, next.after.activity.target, ctx.now(), move->motion.yaw, move->motion.waypoint};
}

} // namespace
} // namespace circuit::gameplay::animal
