// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_travel.hpp"
#include "boat.hpp"
#include "gateway.hpp"
#include "internal.hpp"
#include "item_travel.hpp"
#include "mount.hpp"
#include "portal_item.hpp"
#include "rider_stack.hpp"
#include <circuit/gameplay/end_gateway.hpp>
#include <circuit/gameplay/entity_clock.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::travel {
using contracts::DimensionId;
namespace {
// Both releases leave llama spit behind at a Nether portal. Fishing
// bobbers and what hangs on a wall have no recording and stay.
bool stays(EntityKind kind, int protocol) noexcept {
    using enum EntityKind;
    switch (kind) {
    case wither: case ender_dragon: case eye_of_ender: case area_effect_cloud: case marker: case interaction:
    case item_display: case block_display: case text_display: case evoker_fangs: case ominous_item_spawner:
    case lightning_bolt: return true;
    case llama_spit: case fishing_bobber: return true;
    case shulker_bullet: return protocol == 769;
    default: return hanging_kind(kind);
    }
}

// The zero-speed breeding profile is separate from the NoAI animals
// that crossed on both official servers (travel/nether_arrivals).
bool controlled_animal(const Entity& e) noexcept {
    return animal_species(e.kind) && e.animal().activity.origin == animal::BreedOrigin::controlled;
}

bool projectile(EntityKind kind) noexcept {
    using enum EntityKind;
    switch (kind) {
    case arrow: case trident: case snowball: case egg: case ender_pearl: case splash: case experience_bottle:
    case fireball: case small_fireball: case dragon_fireball: case wither_skull: case wind_charge:
    case breeze_wind_charge: case shulker_bullet: case firework_rocket: return true;
    default: return false;
    }
}

std::optional<PortalContact> touched(RuleContext& ctx, const Entity& e, contracts::Vec3 start, contracts::Vec3 end,
                                     bool gateways = false) {
    // Teleporting is not a movement through the cells in between.
    const auto dx = end.x - start.x, dz = end.z - start.z;
    if ((e.kind == EntityKind::enderman || e.kind == EntityKind::shulker) && dx * dx + dz * dz > 16.) start = end;
    const auto box = entity_box(e);
    const PortalBody body{box.max_x - box.min_x, box.max_y - box.min_y, box.min_y - e.position.y};
    const bool axes = ctx.bundle().protocol != 769 && !projectile(e.kind);
    return portal_contact(ctx, body, start, end, axes ? ItemPath::separate_axes : ItemPath::straight, gateways);
}
} // namespace

bool eligible(const Entity& e, int protocol) noexcept {
    return e.kind != EntityKind::item && !e.returns && !stays(e.kind, protocol) && !controlled_animal(e);
}

std::uint16_t cooldown(EntityKind kind) noexcept {
    if (kind == EntityKind::boat || kind == EntityKind::minecart) return 10;
    return projectile(kind) ? 2 : 300;
}

bool leaves_at_once(EntityKind kind) noexcept {
    if (kind == EntityKind::falling_block || kind == EntityKind::end_crystal) return true;
    return projectile(kind) && kind != EntityKind::firework_rocket;
}

Route route(RuleContext& ctx, const Entity& e) {
    if (!e.gateway_cell) return Route::none;
    switch (e.contact_kind) {
    case PortalContactKind::nether: return ctx.dimension() == DimensionId::the_end ? Route::none : Route::nether;
    case PortalContactKind::end: return ctx.dimension() == DimensionId::the_nether ? Route::none : Route::end;
    case PortalContactKind::gateway: return Route::none; // It stays in its level (gates::visit).
    case PortalContactKind::unrecorded: break;
    }
    const auto cell = ctx.block(*e.gateway_cell);
    if (gateway::block(cell)) return Route::none; // It stays in its level (gates::visit).
    if (cell == end_portal_block()) return ctx.dimension() == DimensionId::the_nether ? Route::none : Route::end;
    return ctx.dimension() == DimensionId::the_end ? Route::none : Route::nether;
}

bool departs(RuleContext& ctx, EntityId id, bool after_turn) {
    const auto* e = ctx.peek_entity(id);
    if (!e || !e->gateway_cell || e->gateway_wait || ctx.bundle().rules->id != contracts::portal_rules) return false;
    if (leaves_at_once(e->kind) != after_turn || (e->last_tick == ctx.now()) != after_turn) return false;
    if (!eligible(*e, ctx.bundle().protocol) || ctx.vehicle_of(id).value) return false;
    for (const auto rider : riders(*e))
        if (const auto* body = ctx.peek_entity(rider); !body || controlled_animal(*body)) return false;
    const auto way = route(ctx, *e);
    return way != Route::none && !(way == Route::nether && nether_closed(ctx));
}

void open_turn(RuleContext& ctx, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    if (!e || !e->in_transit() || e->returns || e->last_tick == ctx.now()) return;
    // Nobody leaves for a closed Nether, but the attempt starts the cooldown
    // (both official servers, travel/shut).
    if (route(ctx, *e) == Route::nether && nether_closed(ctx)) {
        auto& live = *ctx.entity(id);
        live.gateway_cell.reset();
        live.contact_kind = PortalContactKind::unrecorded;
        return start_cooldown(live);
    }
    if (!e->gateway_wait) return gates::visit(ctx, id);
    if (!leaves_at_once(e->kind) || e->kind == EntityKind::shulker_bullet) --ctx.entity(id)->gateway_wait;
}

void close_turn(RuleContext& ctx, EntityId id, contracts::Vec3 start) {
    const auto* e = ctx.peek_entity(id);
    if (!e || e->kind == EntityKind::item || e->returns || e->last_tick != ctx.now()) return;
    const bool at_once = leaves_at_once(e->kind);
    if (eligible(*e, ctx.bundle().protocol) && !e->gateway_cell && !ctx.vehicle_of(id).value)
        if (const auto contact = touched(ctx, *e, start, e->position, at_once)) {
            auto& live = *ctx.entity(id);
            if (live.gateway_wait) live.gateway_wait = cooldown(live.kind);
            else if (at_once && contact->nether && nether_closed(ctx)) {
                live.gateway_wait = cooldown(live.kind);
                if (live.kind == EntityKind::arrow || live.kind == EntityKind::trident) --live.gateway_wait;
                return;
            }
            else {
                live.gateway_cell = contact->cell;
                live.contact_kind = contact->gateway ? PortalContactKind::gateway :
                                    contact->nether ? PortalContactKind::nether : PortalContactKind::end;
            }
            if (contact->gateway && live.gateway_cell) {
                gates::visit(ctx, id);
                // An arrow and a trident finish their turn on the other side.
                if (auto* landed = ctx.entity(id); landed && landed->gateway_wait &&
                    (landed->kind == EntityKind::arrow || landed->kind == EntityKind::trident)) --landed->gateway_wait;
                return;
            }
        }
    if (e = ctx.peek_entity(id); e->gateway_wait && at_once && e->kind != EntityKind::shulker_bullet)
        --ctx.entity(id)->gateway_wait;
}

bool leaving(RuleContext& ctx, const Entity& e, contracts::Vec3 start, contracts::Vec3 end) {
    if (ctx.bundle().rules->id != contracts::portal_rules || e.in_transit() ||
        !eligible(e, ctx.bundle().protocol) || ctx.vehicle_of(e.id).value) return false;
    const auto contact = touched(ctx, e, start, end);
    return contact && !(contact->nether && nether_closed(ctx));
}

std::vector<EntityId> riders(const Entity& e) {
    std::vector<EntityId> out;
    if (e.is_vehicle()) {
        for (const auto& seat : e.vehicle_ride().read().seats)
            if (seat.creature.value) out.push_back(seat.creature);
    } else if (const auto rider = e.jockey(); rider.value) out.push_back(rider);
    for (const auto& seat : e.aboard.read().seats)
        if (seat.creature.value) out.push_back(seat.creature);
    return out;
}

void forget_rider(Entity& e, EntityId id) {
    if (stacks::aboard(e, id)) {
        std::erase_if(e.aboard.edit().seats, [&](const BoatSeat& seat) { return seat.creature == id; });
        return;
    }
    if (!e.is_vehicle()) {
        if (e.jockey() == id) e.mob().edit_equipped().jockey = {};
        return;
    }
    for (std::size_t i = 0; i < e.vehicle_ride().read().seats.size(); ++i)
        if (e.vehicle_ride().read().seats[i].creature == id) return e.vehicle_ride().edit().vacate(i);
}

void rename_rider(Entity& e, EntityId from, EntityId to) {
    if (stacks::aboard(e, from)) {
        for (auto& seat : e.aboard.edit().seats)
            if (seat.creature == from) seat.creature = to;
        return;
    }
    if (!e.is_vehicle()) {
        e.mob().edit_equipped().jockey = to;
        return;
    }
    for (auto& seat : e.vehicle_ride().edit().seats)
        if (seat.creature == from) seat.creature = to;
}

void renew(Entity& e, EntityId id, const contracts::VersionBundle& bundle) {
    e.id = id;
    e.place = {};
    restart_entity_clock(e, bundle);
}

std::vector<contracts::PlayerKey> seated_players(const Entity& e) {
    std::vector<contracts::PlayerKey> out;
    const auto take = [&](contracts::PlayerKey key) { if (key != contracts::PlayerKey{}) out.push_back(key); };
    if (e.is_vehicle())
        for (const auto& seat : e.vehicle_ride().read().seats) take(seat.player);
    else if (mounts::rideable(e.kind))
        for (const auto key : mounts::passengers(e)) take(key);
    for (const auto& seat : e.aboard.read().seats) take(seat.player);
    return out;
}

namespace {
template <class Number> struct Angles { Number *yaw{}, *pitch{}; };
// The direction that a body keeps which is neither a creature nor a vehicle.
// Null: it is not part of the entity's state.
template <class Number = float, class Body> Angles<Number> angles(Body& e) {
    using enum EntityKind;
    const auto both = [](auto& body) { return Angles<Number>{&body.yaw, &body.pitch}; };
    const auto thrown = [&](auto& shot) { return shot ? both(*shot) : Angles<Number>{}; };
    if (e.directional_projectile()) return both(e.fireball());
    if (e.exhibition()) return both(e.exhibit().object);
    switch (e.kind) {
    case item: return both(e.item().rotation);
    case trident: return both(e.trident());
    case firework_rocket: return both(e.rocket());
    case arrow: return thrown(e.arrow().shot);
    case snowball: return thrown(e.snowball().thrown);
    case egg: return thrown(e.egg().thrown);
    case experience_bottle: return thrown(e.experience_bottle().thrown);
    case splash: return thrown(e.splash().thrown);
    case ender_pearl: return thrown(e.ender_pearl().thrown);
    case eye_of_ender: return both(e.eye());
    case ender_dragon: return both(e.dragon());
    case evoker_fangs: return both(e.fangs());
    case ominous_item_spawner: return both(e.ominous_item());
    case end_crystal: return {&e.crystal().yaw, nullptr};
    default: return {};
    }
}
} // namespace

float yaw(const Entity& e) noexcept {
    using enum EntityKind;
    if (animal_species(e.kind)) return e.animal_traits().body_yaw(e.animal().activity.yaw);
    if (e.has_ground_body()) return e.hostile_mob().yaw;
    if (e.undead_family()) return e.undead().yaw;
    if (e.fish_family()) return e.fish().yaw;
    if (e.kind == boat) return e.boat().yaw;
    if (e.kind == minecart) return e.minecart().yaw;
    if (e.kind == endermite) return e.endermite().yaw;
    const auto at = angles<const float>(e).yaw;
    return at ? *at : 0.f;
}

float pitch(const Entity& e) noexcept {
    using enum EntityKind;
    if (animal_species(e.kind)) return e.animal_traits().pitch;
    if (e.has_ground_body()) return e.hostile_mob().pitch;
    if (e.undead_family()) return e.undead().pitch;
    if (e.fish_family()) return e.fish().pitch;
    if (e.kind == boat) return e.boat().fittings.pitch;
    if (e.kind == minecart) return e.minecart().pitch;
    if (e.kind == endermite) return e.endermite().pitch;
    const auto at = angles<const float>(e).pitch;
    return at ? *at : 0.f;
}

void face(Entity& e, float angle) {
    using enum EntityKind;
    const auto both = [&](auto& body) {
        body.head_yaw += angle - body.yaw;
        body.yaw = angle;
    };
    if (animal_species(e.kind)) {
        auto pose = e.animal_traits();
        auto& a = e.animal();
        pose.yaw = std::fmod(angle, 360.f);
        if (a.activity.walking()) {
            a.activity.yaw = pose.steering_yaw();
            if (!pose.mobile) pose.yaw = pose.pitch = 0.f;
        }
        if (a.timers.no_ai && a.fixed_profile())
            pose.held_motion = !a.no_gravity || e.velocity != contracts::Vec3{} || e.fall_distance != 0;
        if (e.valid_animal_traits(pose)) (void)e.set_animal_traits(pose);
        return;
    }
    if (e.has_ground_body()) return both(e.hostile_mob());
    if (e.undead_family()) return both(e.undead());
    if (e.fish_family()) return both(e.fish());
    // The angle of these stays within one revolution.
    const auto wrapped = std::abs(angle) < 360.f ? angle : std::fmod(angle, 360.f);
    if (e.kind == boat) {
        e.boat().yaw = std::remainder(angle, 360.f);
        if (e.boat().yaw >= 180.f) e.boat().yaw -= 360.f;
    } else if (e.kind == minecart) {
        e.minecart().yaw = wrapped < 0.f ? wrapped + 360.f : wrapped;
        if (e.minecart().yaw >= 360.f) e.minecart().yaw = 0.f;
    } else if (e.kind == endermite) both(e.endermite());
    else if (const auto to = angles(e).yaw) *to = e.kind == item || e.directional_projectile() ? angle : wrapped;
}

bool look(Entity& e, float yaw, float pitch) {
    using enum EntityKind;
    const auto body = [&](auto& m) {
        m.yaw = m.head_yaw = yaw;
        m.pitch = pitch;
    };
    if (animal_species(e.kind)) {
        auto traits = e.animal_traits();
        traits.yaw = yaw;
        traits.pitch = pitch;
        // A walking animal keeps the same direction in its movement state.
        if (e.animal().activity.walking()) e.animal().activity.yaw = traits.steering_yaw();
        return e.set_animal_traits(traits);
    }
    if (e.has_ground_body()) body(e.hostile_mob());
    else if (e.fish_family()) body(e.fish());
    else if (e.undead_family()) body(e.undead());
    else if (e.kind == endermite) body(e.endermite());
    else if (e.kind == minecart) {
        e.minecart().yaw = yaw;
        e.minecart().pitch = pitch;
    } else if (e.kind == boat) {
        e.boat().yaw = yaw;
        e.boat().fittings.pitch = pitch;
    } else {
        const auto to = angles(e);
        if (to.yaw) *to.yaw = yaw;
        if (to.pitch) *to.pitch = pitch;
    }
    return true;
}

void turn(Entity& e, float degrees) {
    if (degrees != 0.f) face(e, yaw(e) + degrees);
}

bool centered(const Entity& e) noexcept {
    return animal_species(e.kind) || e.has_ground_body() || e.undead_family() || e.fish_family() ||
           e.kind == EntityKind::endermite || e.is_vehicle();
}

void forget_way(Entity& e) {
    if (!animal_species(e.kind)) return;
    auto& a = e.animal();
    a.activity.cancel();
    a.food_follow.active = false;
    a.food_follow.waypoint = 0;
    a.leisure.stop();
}

void enter_level(Entity& e, DimensionId to) {
    e.gateway_cell.reset();
    e.contact_kind = {};
    // The levels that run later give it a second turn in this tick.
    if (to != DimensionId::overworld && leaves_at_once(e.kind) && e.last_tick) --e.last_tick;
    if (!animal_species(e.kind)) return;
    forget_way(e);
    using enum animal::BreedOrigin;
    auto& brain = e.animal().activity;
    if (to == DimensionId::overworld) {
        if (brain.origin == egg_cow) brain.origin = mobile;
        else if (brain.origin == egg_flock) brain.origin = walking_flock;
    } else if (brain.origin == mobile || brain.origin == wild_cow || brain.origin == cage_cow) brain.origin = egg_cow;
    else if (brain.origin == walking_flock || brain.origin == wild_flock || brain.origin == cage_flock)
        brain.origin = egg_flock;
}

void start_cooldown(Entity& e) {
    if (e.kind == EntityKind::item) e.item().portal = {false, 300};
    else e.gateway_wait = cooldown(e.kind);
}

void ride_along(const Entity& lead, Entity& rider, float turned) {
    turn(rider, turned);
    rider.position = boats::seat_of(lead, rider);
    // Only the column of the vehicle is sure to be there on arrival.
    if (contracts::chunk_of(contracts::block_of(rider.position)) != contracts::chunk_of(contracts::block_of(lead.position)))
        rider.position.x = lead.position.x, rider.position.z = lead.position.z;
    rider.velocity = {};
    rider.on_ground = false;
    rider.fall_distance = 0;
}

void rise(RuleContext& ctx, contracts::PlayerKey key) {
    auto hand = ctx.player(key).avatar->position;
    hand.y += 1.32;
    plan_close(ctx, {key, hand, {}}).value()();
}

Presence settle(RuleContext& ctx, const Entity& lead, contracts::PlayerKey key, float turned) {
    auto& inv = ctx.player(key);
    auto& a = inv.avatar.value();
    inv.profile.enter();
    if (ctx.dimension() == DimensionId::the_nether) inv.profile.entered_nether = a.position;
    else inv.profile.entered_nether.reset();
    a.dimension = ctx.dimension();
    a.vehicle = lead.id;
    a.position = boats::player_seat(lead);
    a.yaw += turned;
    a.clear_motion();
    a.on_ground = false;
    a.fall_distance = 0;
    a.portal = {}; // Only the vehicle has a cooldown.
    return {key, a.position, false, a.held};
}

void follow_seats(RuleContext& ctx, const Entity& lead) {
    for (const auto key : seated_players(lead)) {
        const auto feet = boats::player_seat(lead);
        auto& a = *ctx.player(key).avatar;
        a.position = feet;
        a.fall_distance = 0;
        ctx.relocate_player(key, feet);
    }
}

} // namespace circuit::gameplay::detail::travel
