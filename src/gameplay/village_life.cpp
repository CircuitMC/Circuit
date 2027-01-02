// SPDX-License-Identifier: AGPL-3.0-only
#include "village_life.hpp"
#include "village_food.hpp"
#include "block_ray.hpp"
#include "creeper.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include "village_site.hpp"
#include "raid.hpp"
#include "village_trade.hpp"
#include "gifts.hpp"
#include "trial_rules.hpp"
#include "ground_walk.hpp"
#include "player_spawn.hpp"
#include "internal.hpp"
#include <circuit/gameplay/living.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay::detail::village {
using namespace contracts;
void restock(VillageState& v, std::int64_t now, std::int64_t day_time) {
    const auto update = [&] {
        for (auto& offer : v.profile.offers) {
            const auto demand = std::int64_t(offer.demand) + 2LL * offer.uses - offer.max_uses;
            offer.demand = static_cast<std::int32_t>(std::clamp<std::int64_t>(demand, INT32_MIN, INT32_MAX));
            offer.uses = 0;
        }
    };
    const auto day = day_time / 24000;
    const bool rollover = v.restock < now - 12000 || (v.stock_day && day > *v.stock_day);
    v.stock_day = day;
    if (rollover) {
        // Each missed visit contributes an empty sales period. If yesterday's
        // quota was exhausted, today's first refill still sees the real sales.
        if (v.restocks < 2) {
            for (auto& offer : v.profile.offers) offer.uses = 0;
            for (auto i = v.restocks; i < 2; ++i) update();
        }
        v.restock = now;
        v.restocks = 0;
    }
    if (v.restocks >= 2 || (v.restocks && v.restock >= now - 2400)) return;
    if (!std::ranges::any_of(v.profile.offers, [](const auto& o) { return o.uses > 0; })) return;
    update();
    v.restock = now;
    ++v.restocks;
}
namespace {
using Job = contracts::Profession;
using Site = std::optional<VillageSite>;

Vec3 center(BlockPos p) { return {p.x + .5, p.y + .5, p.z + .5}; }

double distance2(Vec3 a, Vec3 b) {
    const auto x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
    return x*x + y*y + z*z;
}

bool in_level(RuleContext& ctx, const Site& s) {
    return s && s->dimension == ctx.dimension();
}

bool visible(RuleContext& ctx, const Site& s) {
    return in_level(ctx, s) && ctx.chunk_generation(chunk_of(s->position)).has_value();
}

bool at(RuleContext& ctx, const Entity& e, const Site& s, double distance) {
    return in_level(ctx, s) && distance2(e.position, center(s->position)) <= distance*distance;
}

void signal(RuleContext& ctx, const Entity& e, unsigned code) {
    ctx.record(TraceKind::resident_status, block_of(e.position), e.id.value, code);
}

bool customer(RuleContext& ctx, EntityId id) {
    for (const auto& visitor : ctx.presences()) {
        const auto* other = ctx.peek_player(visitor.player);
        if (other && other->merchant.read().target == id) return true;
    }
    return false;
}

void grow_and_decay(Entity& actor, std::int64_t now) {
    auto& v = actor.edit_resident();
    if (v.age < 0) ++v.age;
    else if (v.age > 0) --v.age;
    if (v.refusal) --v.refusal;
    if (v.golem_delay) --v.golem_delay;
    if (v.panic) --v.panic;
    if (!v.decay) v.decay = now;
    if (v.decay > now - 24000) return;
    v.decay = now;
    std::erase_if(v.gossips, [](VillageGossip& g) {
        constexpr int loss[]{10, 20, 1, 0, 2};
        g.value -= loss[std::to_underlying(g.type)];
        return g.value < 2;
    });
}

void promote(RuleContext& ctx, Entity& e) {
    auto& v = e.edit_resident();
    if (!v.promotion || --v.promotion || v.profile.data.level >= 5 || !v.profile.data.worker()) return;
    ++v.profile.data.level;
    quote_level(ctx, e);
    LivingState list;
    list.effects = e.animal_effects();
    living::give(list, effects::id("regeneration").value(), {0, 200});
    if (!e.set_splash_effects(std::move(list.effects))) throw std::logic_error("villager promotion effects");
    signal(ctx, e, 14);
}

void change_job(RuleContext& ctx, Entity& e, Job job) {
    auto& v = e.edit_resident();
    auto& d = v.profile.data;
    if (d.job == job) return;
    d.job = job;
    v.profile.offers.clear();
    v.empty_offers = false;
    v.promotion = 0;
    if (d.worker()) quote_level(ctx, e);
}

void validate_sites(RuleContext& ctx, Entity& actor, bool trading, bool resting, bool gathering) {
    auto& v = actor.edit_resident();
    const auto& d = v.profile.data;
    // Beds and bells are checked when the schedule calls for them. Losing
    // a workstation, on the other hand, can end a profession at once.
    if (resting && visible(ctx, v.home) && !bed_head(ctx.block(v.home->position))) {
        v.home.reset();
        v.returning_home = false;
    }
    if (gathering && visible(ctx, v.meeting) && site_name(ctx.block(v.meeting->position)) != "bell") v.meeting.reset();
    const auto matches = [&](const Site& s) {
        const auto job = occupation(site_name(ctx.block(s->position)));
        return job != Job::none && (d.job == Job::none || job == d.job);
    };
    // An unemployed villager forgets a site it was given and finds one itself.
    if (visible(ctx, v.work) && (d.job == Job::none || !matches(v.work))) {
        v.work.reset();
        v.released_work = false;
    }
    if (visible(ctx, v.potential_job) && !matches(v.potential_job)) v.potential_job.reset();
    if (!v.work && d.worker() && !d.xp && d.level == 1 && !trading) change_job(ctx, actor, Job::none);
}

// Count reservations only when a search meets a place it could take. There is
// no second mutable POI database to rebuild on checkpoint restore. Both
// potential and accepted jobs cost one ticket. A bell has 32 places.
class Reservations {
public:
    Reservations(RuleContext& ctx, const Entity& actor) {
        const auto p = block_of(actor.position);
        for (auto id : ctx.villagers_in_cells({p.x-96, p.y-96, p.z-96}, {p.x+96, p.y+96, p.z+96})) {
            if (id == actor.id) continue;
            const auto* other = ctx.peek_entity(id);
            if (!other || other->mob().health <= 0.f) continue;
            const auto& v = other->resident();
            if (in_level(ctx, v.home)) places_.emplace_back(v.home->position, SiteKind::home);
            if (in_level(ctx, v.meeting)) places_.emplace_back(v.meeting->position, SiteKind::meeting);
            if (!v.released_work && in_level(ctx, v.work)) places_.emplace_back(v.work->position, SiteKind::job);
            if (in_level(ctx, v.potential_job)) places_.emplace_back(v.potential_job->position, SiteKind::job);
        }
        std::ranges::sort(places_);
    }
    [[nodiscard]] std::size_t at(BlockPos p, SiteKind kind) const {
        return std::ranges::equal_range(places_, std::pair{p, kind}).size();
    }

private:
    std::vector<std::pair<BlockPos, SiteKind>> places_;
};

Site discover(RuleContext& ctx, Entity& actor, bool spare_bed) {
    auto& v = actor.edit_resident();
    bool home = spare_bed || !v.home;
    bool meeting = !spare_bed && !v.meeting;
    bool job = !spare_bed && !v.work && !v.potential_job && v.age >= 0 && v.profile.data.job != Job::nitwit;
    if (!home && !meeting && !job) return {};
    const unsigned skip = job ? std::exchange(v.skipped_jobs, 0) : 0;
    const auto origin = block_of(actor.position);
    auto sites = ctx.village_sites(chunk_of({origin.x-48, origin.y, origin.z-48}),
                                   chunk_of({origin.x+48, origin.y, origin.z+48}));
    if (sites.empty()) return {};
    const auto range = [&](BlockPos p) { return distance2(center(origin), center(p)); };
    std::erase_if(sites, [&](auto p) { return range(p) > 48*48; });
    std::ranges::sort(sites, [&](auto a, auto b) {
        return range(a) != range(b) ? range(a) < range(b) : a < b;
    });
    std::optional<Reservations> taken;
    unsigned attempts{}, jobs{};
    for (const auto p : sites) {
        const auto state = ctx.block(p);
        const auto kind = site_kind(state);
        const bool work = job && kind == SiteKind::job &&
            (v.profile.data.job == Job::none || v.profile.data.job == occupation(site_name(state)));
        const bool bell = meeting && kind == SiteKind::meeting;
        const bool bed = home && kind == SiteKind::home && (!v.home || v.home->position != p);
        if (!work && !bell && !bed) continue;
        if (!taken) taken.emplace(ctx, actor);
        const auto claims = taken->at(p, kind);
        if (claims && (!bell || claims >= 32)) continue;
        if (bed) {
            const auto props = registry::properties(*physics::registry_state_of(state));
            if (std::ranges::any_of(props, [](const auto& pair) {
                    return pair.first == "occupied" && pair.second == "true";
                })) continue;
        }
        if (++attempts > 12) break;
        // Four closed jobs still leave room for one path in this round.
        // Resume in distance order at the next search, after the fifth.
        if (work && ++jobs <= skip) continue;
        if (!can_approach(ctx, actor, origin, p, v.age < 0)) {
            if (work && jobs == skip + 5) {
                v.skipped_jobs = static_cast<std::uint8_t>(jobs);
                job = false;
            }
            continue;
        }
        const VillageSite selected{ctx.dimension(), p};
        if (spare_bed) return selected;
        if (bed) {
            v.home = selected;
            home = false;
            signal(ctx, actor, 14);
        } else if (bell) {
            v.meeting = selected;
            meeting = false;
        } else {
            v.potential_job = selected;
            v.assignment = 1200;
            job = false;
        }
        if (!home && !job && !meeting) break;
    }
    return {};
}

void assign(RuleContext& ctx, Entity& e) {
    auto& v = e.edit_resident();
    if (v.assignment) --v.assignment;
    if (v.potential_job) {
        if (at(ctx, e, v.potential_job, 2.)) {
            const auto position = v.potential_job->position;
            const auto job = occupation(site_name(ctx.block(position)));
            if (job != Job::none) {
                v.work = v.potential_job;
                v.released_work = false;
                change_job(ctx, e, job);
                signal(ctx, e, 14);
            }
            v.potential_job.reset();
            v.assignment = 0;
        } else if (!v.assignment) v.potential_job.reset();
    }
    if (!v.assignment) {
        auto rng = own_random(e);
        v.assignment = static_cast<std::uint16_t>(20 + rng.next_int(20));
        keep_random(e, rng);
        discover(ctx, e, false);
    }
}

std::optional<Vec3> work(RuleContext& ctx, Entity& e, std::int64_t now) {
    auto& v = e.edit_resident();
    if (!visible(ctx, v.work)) return {};
    if (e.tick_count % 10 == 0)
        if (auto plot = tend(ctx, e)) return plot;
    if (!at(ctx, e, v.work, 1.73)) return center(v.work->position);
    if (v.last_work.value_or(0) <= now - 300) {
        auto random = own_random(e);
        const bool perform = random.next_int(2) == 0;
        keep_random(e, random);
        if (perform) {
            v.last_work = now;
            restock(v, now, ctx.sky().day_time);
            if (!e.mob().silent) ctx.record(TraceKind::resident_work, v.work->position, e.id.value,
                                            std::to_underlying(v.profile.data.job));
            bake(ctx, e);
        }
    }
    return {};
}

bool see(RuleContext& ctx, const Entity& from, const Entity& to) {
    const auto a = entity_eye_height(from), b = entity_eye_height(to);
    if (!a || !b) return false;
    const auto p = from.position, q = to.position;
    return !first_block(ctx, {p.x, p.y + *a, p.z}, {q.x, q.y + *b, q.z}, RayPurpose::item);
}

bool ready(const VillageState& v) {
    return !v.age && !v.panic && !v.sleeping && provisions(v) >= 12;
}

void birth(RuleContext& ctx, Entity& a, Entity& b) {
    auto& left = a.edit_resident();
    auto& right = b.edit_resident();
    left.stop_courtship();
    right.stop_courtship();
    eat(left);
    eat(right);
    auto spare = discover(ctx, a, true);
    if (!spare || !ctx.can_spawn_linked(1)) {
        signal(ctx, a, 13);
        signal(ctx, b, 13);
        return;
    }
    left.age = right.age = 6000;
    Entity child{EntityKind::villager};
    child.position = a.position;
    prepare_hostile_mob(ctx, child);
    auto& baby = child.edit_resident();
    baby.age = -24000;
    baby.can_pick_up = true;
    baby.home = spare;
    auto random = own_random(a);
    const auto ancestry = random.next_float();
    if (ancestry >= .5f) baby.profile.data.type = left.profile.data.type;
    else if (ancestry >= .25f) baby.profile.data.type = right.profile.data.type;
    keep_random(a, random);
    child.last_tick = ctx.now();
    const auto id = ctx.spawn_entity(child);
    const auto& born = *ctx.peek_entity(id);
    record_spawn(ctx, id, born);
    signal(ctx, born, 12);
}

void exchange(const std::vector<VillageGossip>& source, VillageState& dest, LevelRandom& rng) {
    // Draw in proportion to the absolute contribution. Copy the strongest
    // report about the same actor, never sum the same story twice.
    constexpr int cost[]{10, 20, 5, 100, 20};
    constexpr int weight[]{5, 1, 1, 5, 1};
    std::vector<int> cumulative;
    int total{};
    for (const auto& report : source) {
        const int n = std::min(report.value, 200);
        total += weight[std::to_underlying(report.type)] * n;
        cumulative.push_back(total);
    }
    if (!total) return;
    for (int i = 0; i < 10; ++i) {
        const auto index = std::upper_bound(cumulative.begin(), cumulative.end(), rng.next_int(total));
        const auto& report = source[static_cast<std::size_t>(index - cumulative.begin())];
        const auto value = report.value - cost[std::to_underlying(report.type)];
        if (value < 2 || report.type == GossipType::major_positive) continue;
        int old{};
        for (const auto& known : dest.gossips)
            if (known.target == report.target && known.type == report.type) old = known.value;
        if (value > old) gossip(dest, report.target, report.type, value - old);
    }
}

bool rested(const VillageState& v, std::int64_t now) {
    return v.last_slept && *v.last_slept <= now && *v.last_slept > now-24000 && !v.golem_delay;
}

bool golem_space(RuleContext& ctx, BlockPos p) {
    if (!within_border(p) || !ctx.world().contains_y(p.y+2) || !ctx.world().contains_y(p.y-1)) return false;
    const auto floor = ctx.block(p.relative(Direction::down));
    if (!is_solid(floor) || floor.is_unloaded()) return false;
    const physics::Aabb area{p.x-.2, double(p.y), p.z-.2, p.x+1.2, p.y+2.7, p.z+1.2};
    for (int dx=-1; dx<=1; ++dx) for (int dz=-1; dz<=1; ++dz) for (int dy=0; dy<3; ++dy) {
        const BlockPos where{p.x+dx, p.y+dy, p.z+dz};
        const auto s = ctx.block(where);
        if (s.is_unloaded() || is_lava(s)) return false;
        for (const auto& b : physics::collision_boxes(s, ctx.bundle().schema.content_release)) {
            const physics::Aabb cell{b.min_x, b.min_y, b.min_z, b.max_x, b.max_y, b.max_z};
            if (area.intersects(cell.move(where.x, where.y, where.z))) return false;
        }
    }
    return true;
}

void defend(RuleContext& ctx, Entity& actor, std::int64_t now, unsigned required) {
    if (!rested(actor.resident(), now) || !ctx.can_spawn_linked(1)) return;
    const auto area = entity_box(actor);
    const auto neighbors = entities_intersecting(ctx, area.inflate(10., 10., 10.));
    unsigned present{};
    for (auto id : neighbors) {
        const auto* other = ctx.peek_entity(id);
        if (!other) continue;
        if (other->kind == EntityKind::iron_golem && other->mob().health > 0.f) return;
        if (other->kind == EntityKind::villager && other->mob().health > 0.f &&
            rested(other->resident(), now)) ++present;
    }
    if (present < required) return;
    const auto origin = block_of(actor.position);
    auto random = own_random(actor);
    std::optional<BlockPos> point;
    for (unsigned attempt = 0; attempt < 10 && !point; ++attempt) {
        const auto x = origin.x + random.next_int(17) - 8;
        const auto z = origin.z + random.next_int(17) - 8;
        for (int dy=6; dy>=-6; --dy) {
            const BlockPos p{x, origin.y+dy, z};
            if (golem_space(ctx, p)) { point = p; break; }
        }
    }
    keep_random(actor, random);
    if (!point) return;
    Entity protector{EntityKind::iron_golem};
    protector.position = {point->x+.5, double(point->y), point->z+.5};
    protector.last_tick = ctx.now();
    prepare_hostile_mob(ctx, protector);
    const auto id = ctx.spawn_entity(protector);
    record_spawn(ctx, id, *ctx.peek_entity(id));
    for (auto neighbor : neighbors) {
        const auto* other = ctx.peek_entity(neighbor);
        if (other && other->kind == EntityKind::villager)
            ctx.entity(neighbor)->edit_resident().golem_delay = 600;
    }
}

int danger_range(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case zombie: case husk: case drowned: case zombie_villager: case vex: return 8;
    case vindicator: case zoglin: return 10;
    case evoker: case illusioner: case ravager: return 12;
    case pillager: return 15;
    default: return 0;
    }
}

std::optional<Vec3> danger(RuleContext& ctx, Entity& e) {
    auto& v = e.edit_resident();
    if (!v.panic && (e.tick_count + e.id.value) % 10) return {};
    const auto area = entity_box(e);
    const auto pos = e.position;
    double best = 256.;
    std::optional<Vec3> threat;
    for (const auto id : entities_intersecting(ctx, area.inflate(16., 16., 16.))) {
        const auto* target = ctx.peek_entity(id);
        if (!target) continue;
        if (target->kind == EntityKind::iron_golem && target->mob().health > 0.f) {
            v.golem_delay = 600;
            continue;
        }
        const int radius = danger_range(target->kind);
        if (!radius || (target->zombie_family() ? target->zombie().health : target->mob().health) <= 0.f) continue;
        const auto d = distance2(pos, target->position);
        if (d >= best || d > radius*radius || !see(ctx, e, *target)) continue;
        best = d;
        threat = target->position;
    }
    if (!threat) return {};
    v.panic = std::max<std::uint16_t>(v.panic, 20);
    const auto x = pos.x - threat->x, z = pos.z - threat->z;
    const auto n = std::max(.001, std::hypot(x,z));
    return Vec3{pos.x + x*8/n, pos.y, pos.z + z*8/n};
}

// Where the nearest player in sight stands, if that one is a hero of the
// village. A nearer player without the effect keeps a farther hero from a
// gift (probe villages/hero_breaks).
std::optional<Vec3> hero_in_sight(RuleContext& ctx, const Entity& e) {
    static const auto effect = effects::id("hero_of_the_village").value();
    std::optional<Vec3> best;
    double range = 256.;
    for (const auto& p : ctx.presences()) {
        const auto d = distance2(e.position, p.position);
        if (p.spectator || d >= range) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead) continue;
        const auto eye = entity_eye_height(e).value_or(1.62f);
        const auto pose = ctx.player_pose(p.player);
        const double height = player::tall(pose == 3 ? .4 : pose == 5 ? 1.27 : 1.62, pose);
        if (first_block(ctx, {e.position.x, e.position.y + eye, e.position.z},
                        {p.position.x, p.position.y + height, p.position.z}, RayPurpose::item)) continue;
        range = d;
        best = living::amplifier(inv->avatar->living, effect) ? std::optional{p.position} : std::nullopt;
    }
    return best;
}

std::string gift_table(const VillageState& v) {
    const auto job = v.profile.data.job;
    const auto name = v.age < 0 ? "baby" : job == Job::none || job == Job::nitwit ? "unemployed" : professions[std::to_underlying(job)];
    return std::format("minecraft:gameplay/hero_of_the_village/{}_gift", name);
}

struct Thanks {
    bool waits{};
    std::optional<Vec3> way{};
};

// Gifts to a hero of the village (probes villages/hero_gifts and
// villages/hero_breaks). The wait passes only while a hero is seen. Its last
// 100 ticks are the try: the villager comes within five blocks and, from the
// 20th tick on, throws what its table gives, aimed at the hero's feet from .3
// below its own eyes. A try that fails starts another wait.
Thanks thank(RuleContext& ctx, Entity& e) {
    auto& v = e.edit_resident();
    constexpr std::uint16_t wait = 600, step = 20, attempt = VillageState::gift_attempt;
    const auto again = [&] {
        auto random = own_random(e);
        v.gift_delay = static_cast<std::uint16_t>(wait + attempt + random.next_int(6001));
        keep_random(e, random);
    };
    if (v.gift_delay == 0 || v.gift_delay > attempt) {
        if ((e.tick_count + e.id.value) % step || !hero_in_sight(ctx, e)) return {};
        v.gift_delay = v.gift_delay ? std::max<std::uint16_t>(attempt, v.gift_delay - step) : wait + attempt;
        return {};
    }
    if (v.gift_delay == 1) {
        again();
        return {};
    }
    --v.gift_delay;
    const auto hero = hero_in_sight(ctx, e);
    if (!hero) return {};
    const auto from = block_of(e.position), to = block_of(*hero);
    const auto x = to.x - from.x, y = to.y - from.y, z = to.z - from.z;
    if (x * x + y * y + z * z >= 25) return {.way = hero};
    if (v.gift_delay > attempt - step) return {.waits = true};
    auto reward = trial_rules::draw(ctx, from, gift_table(v));
    if (reward && !ctx.can_spawn_linked(static_cast<unsigned>(reward->items.size()))) return {.waits = true};
    again();
    if (!reward) return {};
    reward->commit(ctx);
    const Vec3 way{hero->x - e.position.x, hero->y - e.position.y, hero->z - e.position.z};
    const auto length = std::sqrt(way.x * way.x + way.y * way.y + way.z * way.z);
    const auto speed = length < 1e-4 ? 0. : .3 / length;
    for (const auto& stack : reward->items)
        gifts::drop(ctx, e, stack, {way.x * speed, way.y * speed, way.z * speed});
    return {.waits = true};
}

std::optional<Vec3> socialize(RuleContext& ctx, Entity& e, std::int64_t now) {
    auto& v = e.edit_resident();
    if (v.age || e.tick_count == 0) {
        v.stop_courtship();
        return {};
    }
    const bool court = ready(v);
    const bool talk = (e.tick_count + e.id.value) % 200 == 0;
    if (!court || !v.mate.value) v.stop_courtship();
    if (!talk && !v.breeding && (!court || (e.tick_count + e.id.value) % 20)) return {};
    const Entity* other{};
    double range = 64.;
    for (const auto id : entities_intersecting(ctx, entity_box(e).inflate(8., 3., 8.))) {
        if (id == e.id) continue;
        const auto* peer = ctx.peek_entity(id);
        if (!peer || peer->kind != EntityKind::villager || peer->mob().health <= 0.f ||
            peer->mob().no_ai || peer->resident().sleeping || peer->resident().panic) continue;
        const auto d = distance2(e.position, peer->position);
        if (d >= range || !see(ctx, e, *peer)) continue;
        const auto& candidate = peer->resident();
        if (v.breeding && (v.mate != id || candidate.mate != e.id || !ready(candidate))) continue;
        if (!v.breeding && candidate.breeding && !talk) continue;
        if (!talk && !ready(peer->resident())) continue;
        if (customer(ctx, id)) continue;
        range = d;
        other = peer;
    }
    if (!other) { v.stop_courtship(); return {}; }
    const auto target = other->position;
    auto& partner = *ctx.entity(other->id);
    auto& mate = partner.edit_resident();
    if (talk && range <= 4.) {
        // The first exchange waits for both speakers. Five rested
        // villagers can call a golem even after meeting hours (11000).
        const bool converse = e.tick_count >= 1200 && partner.tick_count >= 1200;
        if (converse) {
            auto rng = own_random(e);
            const auto original = v.gossips;
            exchange(mate.gossips, v, rng);
            exchange(original, mate, rng);
            keep_random(e, rng);
        }
        share(ctx, e, partner);
        if (converse) defend(ctx, e, now, 5);
    }
    if (!court || !ready(mate) || !ready(v)) {
        v.stop_courtship();
        return {};
    }
    if (!v.breeding && !mate.breeding) {
        auto rng = own_random(e);
        v.breeding = mate.breeding = static_cast<std::uint16_t>(275 + rng.next_int(50));
        v.mate = partner.id;
        mate.mate = e.id;
        keep_random(e, rng);
        signal(ctx, e, 12);
        signal(ctx, partner, 12);
    }
    if (!v.breeding || !mate.breeding) return {};
    if (range > 5.) {
        if (!--v.breeding) {
            v.stop_courtship();
            mate.stop_courtship();
        }
        return target;
    }
    if (v.breeding % 35 == 0) signal(ctx, e, 12);
    if (!--v.breeding) birth(ctx, e, partner);
    else e.mob().activity.search_delay = 1;
    return {};
}

} // namespace

void release_work(RuleContext& ctx, BlockPos p) {
    // The ticket belongs to the block. The worker checks its memory on
    // its own turn, by which time the same kind of block may be back.
    for (auto id : ctx.villagers_in_cells({p.x-96, p.y-96, p.z-96}, {p.x+96, p.y+96, p.z+96})) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->resident().work == VillageSite{ctx.dimension(), p})
            ctx.entity(id)->edit_resident().released_work = true;
    }
}

void hear_bell(RuleContext& ctx, BlockPos p) {
    for (auto id : ctx.villagers_in_cells({p.x-32, p.y-32, p.z-32}, {p.x+32, p.y+32, p.z+32})) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->mob().no_ai || e->mob().health <= 0.f) continue;
        const auto& v = e->resident();
        if (v.sleeping || !in_level(ctx, v.home) || v.meeting != VillageSite{ctx.dimension(), p} ||
            !at(ctx, *e, v.meeting, 32.)) continue;
        ctx.entity(id)->edit_resident().returning_home = true;
    }
}

void witnesses(RuleContext& ctx, const Entity& victim, PlayerKey killer) {
    if (killer == PlayerKey{} || victim.kind != EntityKind::villager || victim.mob().health > 0.f) return;
    for (const auto id : entities_intersecting(ctx, entity_box(victim).inflate(16., 16., 16.))) {
        if (id == victim.id) continue;
        const auto* witness = ctx.peek_entity(id);
        if (!witness || witness->kind != EntityKind::villager || witness->mob().health <= 0.f ||
            !see(ctx, *witness, victim)) continue;
        gossip(ctx.entity(id)->edit_resident(), killer, GossipType::major_negative, 25);
    }
}

void protect(RuleContext& ctx, Entity& guard) {
    auto& m = guard.mob();
    if (m.player_created || m.no_ai || m.anger_time || !ctx.difficulty() ||
        (guard.tick_count + guard.id.value) % 10) return;
    const auto nearby = entities_intersecting(ctx, entity_box(guard).inflate(10., 8., 10.));
    for (const auto& p : ctx.presences()) {
        if (distance2(p.position, guard.position) > 100.) continue;
        const auto* user = ctx.peek_player(p.player);
        if (!user || !user->avatar || user->avatar->living.dead || !survival_like(user->avatar->game_mode)) continue;
        for (const auto id : nearby) {
            const auto* local = ctx.peek_entity(id);
            if (!local || local->kind != EntityKind::villager || local->mob().health <= 0.f ||
                reputation(local->resident(), p.player) > -100) continue;
            m.angry_at = p.player;
            m.anger_time = 400;
            return;
        }
    }
}

std::optional<Vec3> turn(RuleContext& ctx, Entity& e) {
    const auto now = static_cast<std::int64_t>(std::min<Tick>(ctx.now(), INT64_MAX));
    grow_and_decay(e, now);
    auto& v = e.edit_resident();
    auto& m = e.mob();
    if (m.no_ai) { v.stop_courtship(); return {}; }
    const auto t = ctx.sky().day_time % 24000;
    const bool resting = v.profile.data.job == Job::nitwit ? t >= 14000 || t < 2000 : t >= 12000 || t < 10;
    const bool gathering = t >= 9000 && t < 11000;
    const bool trading = customer(ctx, e.id);
    m.activity.search_delay = trading ? 1 : 0;
    const auto flee = danger(ctx, e);
    auto* encounters = raids::level(ctx);
    const auto* attack = encounters ? raids::at(*encounters, block_of(e.position)) : nullptr;
    const bool shelter = attack && attack->status == RaidStatus::ongoing;
    if (trading || resting || v.panic || v.sleeping || shelter || v.returning_home) v.stop_courtship();
    if (v.sleeping) {
        if (!resting || shelter || v.panic || !visible(ctx, v.home) || !bed_head(ctx.block(v.home->position)))
            villager_bed(ctx, e.id, false);
        return {};
    }
    collect(ctx, e);
    validate_sites(ctx, e, trading, resting, gathering);
    if (trading) return {};
    promote(ctx, e);
    if (v.panic) {
        if (now % 100 == 0) defend(ctx, e, now, 3);
        return flee;
    }
    if (shelter) {
        const auto& site = !attack->started && visible(ctx, v.meeting) ? v.meeting : v.home;
        if (visible(ctx, site) && !at(ctx, e, site, 2.)) return center(site->position);
        m.activity.search_delay = 1;
        return {};
    }
    if (v.returning_home) {
        if (visible(ctx, v.home) && bed_head(ctx.block(v.home->position)) && !at(ctx, e, v.home, 2.))
            return center(v.home->position);
        v.returning_home = false;
    }
    assign(ctx, e);
    if (resting && visible(ctx, v.home)) {
        if (!at(ctx, e, v.home, 2.)) return center(v.home->position);
        if (!v.last_woken || *v.last_woken < now - 100) villager_bed(ctx, e.id, true);
        return {};
    }
    if (!resting) {
        const auto gift = thank(ctx, e);
        if (gift.waits) m.activity.search_delay = 1;
        if (gift.waits || gift.way) return gift.way;
        const auto peer = socialize(ctx, e, now);
        if (peer || m.activity.search_delay) return peer;
    }
    if (visible(ctx, v.potential_job)) return center(v.potential_job->position);
    if (t >= 2000 && t < 9000 && v.age >= 0) return work(ctx, e, now);
    if (gathering && v.age >= 0 && visible(ctx, v.meeting) && !at(ctx, e, v.meeting, 4.))
        return center(v.meeting->position);
    return {};
}
} // namespace circuit::gameplay::detail::village
