// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "statistics.hpp"
#include "mount.hpp"
#include "cart_motion.hpp"
#include "boat.hpp"
#include "entity_travel.hpp"
#include "leash.hpp"
#include "rider_stack.hpp"
#include "root_boat.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <set>

namespace circuit::gameplay::detail::boats {
using namespace contracts;
using Action = PlayerBoat::Action;
// The support point is shared, but each passenger attaches to it at
// a different height. Entity offsets use the precision of their pose.
contracts::Vec3 rail_passenger(const Entity& cart, EntityKind kind) {
    auto feet = cart.position;
    feet.y += .1875;
    using enum EntityKind;
    switch (kind) {
    case skeleton: case zombie: case zombie_villager: case stray: case husk: case drowned:
    case bogged: case piglin: case piglin_brute: case zombified_piglin: feet.y -= .7f; break;
    case wither_skeleton: feet.y -= .875; break;
    case ghast: feet.y += .5; break;
    case villager: case wandering_trader: feet.y -= .1875; break;
    case pillager: case vindicator: case evoker: feet.y -= .6f; break;
    case allay: case vex: feet.y += .04f; break;
    case spider: feet.y -= .3125; break;
    default: break;
    }
    return feet;
}

namespace {
// What turns a rider back to at most 105 degrees from the bow.
float excess(float yaw, float bow) {
    auto diff = std::fmod(static_cast<double>(yaw) - bow, 360.);
    if (diff < -180.) diff += 360.;
    if (diff >= 180.) diff -= 360.;
    return static_cast<float>(std::clamp(diff, -105., 105.) - diff);
}

// Animals; not allays, dolphins, squids, golems, villagers (boat_pairs).
bool sits_ahead(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case armadillo: case axolotl: case bee: case cat: case chicken: case cow: case fox: case frog: case goat: case llama:
    case mooshroom: case ocelot: case panda: case parrot: case pig: case rabbit: case sheep: case strider: case trader_llama:
    case turtle: case wolf: return true;
    default: return false;
    }
}

// Where a boat holds a creature: a chest leaves room only further ahead, and
// two sit one behind the other, animals a little ahead of others (boat_seats).
enum class Bench { alone, front, rear };

contracts::Vec3 boat_seat(const Entity& boat, EntityKind kind, Bench bench) {
    float ahead = boat.boat().chest() ? .15f : 0.f;
    if (bench != Bench::alone) {
        ahead = bench == Bench::front ? .2f : -.6f;
        if (sits_ahead(kind)) ahead += .2f;
    }
    auto feet = boat.position;
    feet.y += boat.boat().raft() ? .5 : .1875;
    if (kind == EntityKind::allay) feet.y += .04f; // own_kinds_in_boats
    const auto angle = -boat.boat().yaw * (std::numbers::pi_v<float> / 180.f);
    feet.x += ahead * static_cast<double>(table_sin(angle));
    feet.z += ahead * static_cast<double>(table_cos(angle));
    return feet;
}

contracts::Vec3 boat_passenger(const Entity& boat, contracts::EntityId passenger, EntityKind kind) {
    const auto& seats = boat.vehicle_ride().read().seats;
    return boat_seat(boat, kind, !seats[1].occupied() || !boat.aboard.read().seats.empty() ? Bench::alone : seats[0].creature == passenger ? Bench::front : Bench::rear);
}

Vec3 rider_feet(const Entity& boat) {
    auto feet = boat.position;
    feet.y -= boat.kind == EntityKind::boat && boat.boat().raft() ? .1 : .4125;
    return feet;
}

// A dying passenger keeps its seat for the nineteen ticks until it is
// removed (both official servers).
bool can_sit(const Entity& passenger, bool rail = false) {
    // A boat only takes creatures narrower than its own collision box. Who
    // rides them comes along (vehicles/pickup).
    if (animal_species(passenger.kind) || passenger.kind == EntityKind::endermite || passenger.undead_family())
        return true;
    if (passenger.fish_family()) return rail;
    if (!passenger.has_ground_body() || passenger.kind == EntityKind::warden) return false;
    const auto box = entity_box(passenger);
    return rail || box.max_x - box.min_x < 1.375;
}

bool can_carry(const Entity& passenger, bool rail = false) {
    if (!can_sit(passenger, rail)) return false;
    if (animal_species(passenger.kind)) return !passenger.animal().injury.dead(passenger.kind);
    if (passenger.kind == EntityKind::endermite) return passenger.endermite().health > 0;
    if (passenger.undead_family()) return passenger.undead().health > 0;
    if (passenger.fish_family()) return passenger.fish().health > 0;
    return passenger.hostile_mob().health > 0;
}

bool ridden(const Entity& e) {
    return e.jockey().value || (mounts::rideable(e.kind) && mounts::passengers(e)[0] != PlayerKey{});
}

// What a vehicle takes along by itself. Armor stands and bats stay
// behind, golems on rails too (kinds_stop_carts, boats_meet), and tadpoles and
// fish in boats (own_kinds_in_boats). A creaking rides nothing (vehicles/pickup).
bool can_board(const Entity& passenger, bool rail = false) {
    return passenger.kind != EntityKind::armor_stand && passenger.kind != EntityKind::bat && passenger.kind != EntityKind::creaking &&
           !(rail && (passenger.kind == EntityKind::iron_golem || passenger.kind == EntityKind::shulker)) && !(!rail && passenger.kind == EntityKind::tadpole) && can_carry(passenger, rail);
}

bool fits(RuleContext& ctx, const physics::Aabb& box) {
    const auto world = ctx.world();
    if (box.min_y < world.min_y || box.max_y > world.min_y + world.height) return false;
    const auto low = std::max(world.min_y, static_cast<int>(std::floor(box.min_y)) - 1);
    for (int x = static_cast<int>(std::floor(box.min_x)); x < box.max_x; ++x)
        for (int z = static_cast<int>(std::floor(box.min_z)); z < box.max_z; ++z) {
            if (!within_border(BlockPos{x, low, z})) return false;
            for (int y = low; y < box.max_y; ++y) {
                const auto cell = ctx.block({x, y, z});
                if (cell.is_unloaded()) return false;
                for (const auto& b : physics::collision_boxes(cell, {x, y, z}, ctx.bundle()))
                    if (box.intersects({x + b.min_x, y + b.min_y, z + b.min_z,
                                        x + b.max_x, y + b.max_y, z + b.max_z})) return false;
            }
        }
    return true;
}

Vec3 rail_exit(RuleContext& ctx, const Entity& cart, const physics::Aabb& shape = player::body({})) {
    const auto center = block_of(cart.position);
    auto v = cart.velocity;
    if (v.x * v.x + v.z * v.z < 1.e-7) {
        const auto a = cart.minecart().yaw * std::numbers::pi / 180.;
        v = {-std::cos(a), 0., std::sin(a)};
    }
    const int fx = std::abs(v.x) >= std::abs(v.z) ? (v.x < 0. ? -1 : 1) : 0;
    const int fz = fx ? 0 : (v.z < 0. ? -1 : 1);
    const int dx = cart::improved(ctx) ? -fx : -fz;
    const int dz = cart::improved(ctx) ? -fz : fx;
    const std::pair<int, int> offsets[]{{dx, dz}, {-dx, -dz}, {dx-dz, dz+dx}, {-dx-dz, -dz+dx},
                                        {dx+dz, dz-dx}, {-dx+dz, -dz-dx}, {-dz, dx}, {dz, -dx}};
    for (const int step : {0, 1, -1}) for (const auto& [x, z] : offsets) {
        const BlockPos cell{center.x + x, center.y + step, center.z + z};
        const auto below = cell.relative(Direction::down);
        if (!ctx.world().contains_y(below.y) || !within_border(cell)) continue;
        const auto support = ctx.block(below);
        if (support.is_unloaded()) continue;
        double h{};
        for (const auto& box : physics::collision_boxes(support, ctx.bundle().schema.content_release))
            h = std::max(h, box.max_y);
        if (h <= 0.) continue;
        const Vec3 p{cell.x + .5, below.y + h, cell.z + .5};
        if (fits(ctx, shape.move(p))) return p;
    }
    return {cart.position.x, cart.position.y + double(.7f), cart.position.z};
}

Vec3 exit_feet(RuleContext& ctx, const Entity& boat, float yaw, const physics::Aabb& shape = player::body({})) {
    if (boat.kind == EntityKind::minecart) return rail_exit(ctx, boat, shape);
    const auto origin = boat.position;
    const Vec3 above{origin.x, origin.y + .5625, origin.z};
    const auto angle = static_cast<double>(yaw) * std::numbers::pi / 180.;
    const auto dx = -std::sin(angle), dz = std::cos(angle);
    constexpr double span = 1.2722768119620014;
    const auto factor = span / std::max(std::abs(dx), std::abs(dz));
    Vec3 target{origin.x + dx * factor, std::floor(above.y), origin.z + dz * factor};
    if (!within_border(target)) return above;
    auto test = block_of(target);
    const auto under = ctx.block(test.relative(Direction::down));
    if (under.is(BlockType::water) || holds_water_fluid(under)) return above;
    for (const auto cell : {test, test.relative(Direction::down)}) {
        const auto state = ctx.block(cell);
        if (state.is_unloaded()) continue;
        double floor = 0.;
        for (const auto& box : physics::collision_boxes(state, ctx.bundle().schema.content_release))
            floor = std::max(floor, box.max_y);
        if (!(floor > 0)) continue;
        target.y = cell.y + floor;
        if (fits(ctx, shape.move(target))) return target;
    }
    return above;
}

void steer(RuleContext& ctx, Entity& boat, std::uint8_t bits) {
    auto& state = boat.vehicle_ride().edit();
    if (state.paddles == bits) return;
    ctx.record(TraceKind::boat_paddles, block_of(boat.position), boat.id.value, state.paddles, bits);
    state.paddles = bits;
    for (unsigned hand = 0; hand != 2; ++hand)
        if (!(bits & (1U << hand))) state.strokes[hand] = 0;
}

// The two waypoint bytes are relative to the old cell at a whole height.
void clear_waypoints(Entity& rider) {
    if (!animal_species(rider.kind)) return;
    rider.animal().activity.waypoint_code = 0;
    rider.animal().food_follow.waypoint = 0;
    rider.animal().leisure.stop();
}

void unseat(RuleContext& ctx, Entity& boat, std::size_t i, bool dismount) {
    const auto seat = boat.vehicle_ride().read().seats[i];
    if (!seat.occupied()) return;
    if (!i) {
        if (boat.kind == EntityKind::boat) steer(ctx, boat, 0);
        else boat.minecart().input = 0;
    }
    boat.vehicle_ride().edit().vacate(i);
    const auto cell = block_of(boat.position);
    if (seat.creature.value) {
        ctx.bind_vehicle(seat.creature, {});
        if (auto* rider = ctx.entity(seat.creature)) clear_waypoints(*rider);
        if (dismount && boat.kind == EntityKind::minecart) {
            const auto feet = rail_exit(ctx, boat);
            if (const auto* passenger = ctx.peek_entity(seat.creature); passenger && entity_level(ctx, feet.y)) {
                const auto src = chunk_of(block_of(passenger->position)), dst = chunk_of(block_of(feet));
                if (src != dst) ctx.record(TraceKind::entity_changed_chunk, block_of(feet), seat.creature.value,
                                           pack_chunk(src), pack_chunk(dst));
                ctx.relocate_entity(seat.creature, feet);
            }
        }
        ctx.record(TraceKind::boat_release, cell, boat.id.value, seat.creature.value);
        return;
    }
    const auto* prior = ctx.peek_player(seat.player);
    if (prior && prior->avatar && prior->avatar->vehicle == boat.id) {
        auto& owner = *ctx.player(seat.player).avatar;
        owner.vehicle = {};
        if (dismount && !owner.living.dead && owner.dimension == ctx.dimension()) {
            owner.position = exit_feet(ctx, boat, owner.yaw);
            owner.on_ground = false;
            owner.fall_distance = 0;
            ctx.relocate_player(seat.player, owner.position);
            vibration::player_event(ctx, vibration::Event::entity_dismount, boat.position, seat.player);
        }
    }
    ctx.record(TraceKind::boat_leave, cell, boat.id.value, seat.player.hi, seat.player.lo);
}

void sync(RuleContext& ctx, Entity& boat) {
    auto& seats = boat.vehicle_ride().edit().seats;
    for (std::size_t i = 0; i < seats.size() && seats[i].occupied();) {
        const auto& seat = seats[i];
        if (seat.creature.value) {
            const auto* body = ctx.peek_entity(seat.creature);
            if (!body || !can_sit(*body, boat.kind == EntityKind::minecart)) {
                unseat(ctx, boat, i, false);
                continue;
            }
            follow(ctx, seat.creature);
        } else {
            const auto* inv = ctx.peek_player(seat.player);
            if (!inv || !inv->avatar || inv->avatar->vehicle != boat.id || inv->avatar->living.dead ||
                inv->avatar->dimension != ctx.dimension() || !ctx.presence_of(seat.player)) {
                unseat(ctx, boat, i, false);
                continue;
            }
            auto& a = *ctx.player(seat.player).avatar;
            const auto p = rider_feet(boat);
            if (a.position != p) {
                a.position = p;
                ctx.relocate_player(seat.player, p);
            }
            if (boat.kind == EntityKind::boat) constrain(a, boat.boat().yaw);
        }
        ++i;
    }
    stacks::sync(ctx, boat.id);
}

// Brings all riders of a body that moved to its new place.
void carry(RuleContext& ctx, EntityId id) {
    auto* body = ctx.entity(id);
    if (!body) return;
    if (body->is_vehicle()) return sync(ctx, *body);
    if (mounts::rideable(body->kind) || body->jockey().value) mounts::sync(ctx, *body);
    stacks::sync(ctx, id);
}

Plan deploy(RuleContext& ctx, const PlayerBoat& use, const PlayerAvatar& actor) {
    const auto* inv = ctx.peek_player(use.player);
    if (actor.vehicle.value || actor.game_mode == 3 ||
        (use.data != offhand_slot && use.data != hotbar_first + actor.held))
        return std::unexpected(ErrorCode::not_usable);
    const auto& stack = inv->slots[use.data];
    Entity hull{EntityKind::boat};
    if (stack.empty() || !from_item(hull, stack, ctx.bundle().protocol) || !ctx.can_spawn_linked(1))
        return std::unexpected(ErrorCode::not_usable);
    auto eye = actor.position;
    const auto pose = ctx.player_pose(use.player);
    eye.y += player::tall(pose == 5 ? 1.27f : (pose == 1 || pose == 3 || pose == 4) ? .4f : 1.62f, pose);
    const auto contact = aim(ctx, eye, use.yaw, use.pitch, actor.game_mode == 1 ? 5. : 4.5);
    if (!contact || !within_border(*contact)) return std::unexpected(ErrorCode::not_usable);
    hull.position = *contact;
    hull.boat().yaw = std::remainder(use.yaw, 360.f);
    if (hull.boat().yaw >= 180.f) hull.boat().yaw -= 360.f;
    const auto bound = entity_box(hull).deflate(1.e-7);
    if (!fits(ctx, bound)) return std::unexpected(ErrorCode::not_usable);
    for (const auto& p : ctx.presences())
        if (!p.spectator && bound.intersects(player::body(p.position, ctx.player_pose(p.player))))
            return std::unexpected(ErrorCode::not_usable);
    for (auto id : entities_intersecting(ctx, bound)) {
        const auto* other = ctx.peek_entity(id);
        if (other && (other->kind == EntityKind::boat || other->kind == EntityKind::minecart || (can_carry(*other) && !ridden(*other))))
            return std::unexpected(ErrorCode::not_usable);
    }
    return [&ctx, hull, use, spend = actor.game_mode != 1] {
        record_spawn(ctx, ctx.spawn_entity(hull), hull);
        vibration::block(ctx, vibration::Event::entity_place, block_of(hull.position), use.player);
        if (spend) {
            auto& inv = ctx.player(use.player);
            auto& held = inv.slots[use.data];
            if (!--held.count) held = {};
            record_slot(ctx, inv, use.data);
        }
    };
}
} // namespace

contracts::Vec3 exit_place(RuleContext& ctx, const Entity& hull, const physics::Aabb& shape, float yaw) {
    return exit_feet(ctx, hull, yaw, shape);
}

void constrain(PlayerAvatar& a, float boat_yaw) {
    a.yaw += excess(a.yaw, boat_yaw);
    a.on_ground = false;
    a.fall_distance = 0;
}

void detach(RuleContext& ctx, PlayerKey player, bool dismount) {
    const auto* inv = ctx.peek_player(player);
    if (!inv || !inv->avatar || !inv->avatar->vehicle.value) return;
    const auto id = inv->avatar->vehicle;
    if (auto* boat = ctx.entity(id); boat && stacks::aboard(*boat, player)) {
        stacks::release(ctx, id, player, dismount ? stacks::Exit::beside : stacks::Exit::stay);
    } else if (boat && boat->is_vehicle()) {
        const auto& seats = boat->vehicle_ride().read().seats;
        for (std::size_t i = 0; i < seats.size(); ++i)
            if (seats[i].player == player) {
                unseat(ctx, *boat, i, dismount);
                return;
            }
    } else if (boat && mounts::rideable(boat->kind)) {
        mounts::leave(ctx, *boat, player, dismount);
    }
    ctx.player(player).avatar->vehicle = {};
}

namespace {
std::optional<std::size_t> free_seat(const Entity* hull) {
    if (!hull || !hull->is_vehicle() || hull->returns) return {};
    const bool rail = hull->kind == EntityKind::minecart;
    if (rail && hull->minecart().load.type() != CartType::passenger) return {};
    const auto& ride = hull->vehicle_ride().read();
    if (!hull->aboard.read().seats.empty()) return {};
    const std::size_t index = ride.seats[0].occupied();
    if (ride.seats[index].occupied() || (index && (rail || hull->boat().chest()))) return {};
    return index;
}
} // namespace

bool seats_another(const Entity& hull, const Entity& rider, std::size_t taken) {
    const bool rail = hull.kind == EntityKind::minecart;
    const std::size_t seats = rail ? hull.minecart().load.type() == CartType::passenger : hull.boat().chest() ? 1 : 2;
    return taken < seats && !rider.leash() && can_carry(rider, rail);
}

Plan seat_user(RuleContext& ctx, EntityId id, PlayerKey key) {
    const auto* hull = ctx.peek_entity(id);
    const auto index = free_seat(hull);
    if (!index || rider_feet(*hull).y < -4096 || rider_feet(*hull).y > 4096) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, id, key, index = *index] {
        auto& boat = *ctx.entity(id);
        auto& actor = *ctx.player(key).avatar;
        actor.clear_motion();
        actor.vehicle = id;
        auto& seats = boat.vehicle_ride().edit().seats;
        seats[index].player = key;
        if (seats[0].creature.value) std::swap(seats[0], seats[1]); // a player sits in front of it (storage/vehicle_return)
        sync(ctx, boat);
        ctx.record(TraceKind::boat_board, block_of(boat.position), id.value, key.hi, key.lo);
        vibration::player_event(ctx, vibration::Event::entity_mount, boat.position, key);
    };
}

Plan seat_creature(RuleContext& ctx, EntityId id, EntityId creature) {
    const auto* hull = ctx.peek_entity(id);
    const auto* body = ctx.peek_entity(creature);
    const auto index = free_seat(hull);
    if (!index || !body || body->returns || body->leash() || stacks::beneath(ctx, creature, id) || !can_carry(*body, hull->kind == EntityKind::minecart))
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, id, creature, index = *index] {
        auto& boat = *ctx.entity(id);
        boat.vehicle_ride().edit().seats[index].creature = creature;
        ctx.bind_vehicle(creature, id);
        ctx.record(TraceKind::boat_pickup, block_of(boat.position), id.value, creature.value);
        follow(ctx, creature);
    };
}

namespace {
// Takes a creature off the seat that its vehicle or mount has for it.
void unlink(RuleContext& ctx, EntityId id, bool dismount) {
    auto* hull = ctx.entity(ctx.vehicle_of(id));
    if (!hull) return;
    if (stacks::aboard(*hull, id)) stacks::release(ctx, hull->id, id, stacks::Exit::stay);
    else if (hull->jockey() == id) {
        hull->mob().edit_equipped().jockey = {};
        ctx.bind_vehicle(id, {});
    } else if (hull->is_vehicle())
        unseat(ctx, *hull, hull->vehicle_ride().read().seats[0].creature == id ? 0 : 1, dismount);
}
} // namespace

void leave_seat(RuleContext& ctx, EntityId creature) {
    auto* hull = ctx.entity(ctx.vehicle_of(creature));
    if (!hull) return;
    if (stacks::aboard(*hull, creature)) stacks::release(ctx, hull->id, creature, stacks::Exit::beside);
    else unlink(ctx, creature, true);
}

void removed(RuleContext& ctx, EntityId id) {
    stacks::release_all(ctx, id, stacks::Exit::carrier_gone);
    unlink(ctx, id, false);
    const auto* e = ctx.peek_entity(id);
    if (!e) return;
    if (e->is_vehicle()) {
        if (!e->vehicle_ride().read().seats[0].occupied()) return;
        auto& hull = *ctx.entity(id);
        unseat(ctx, hull, 1, true);
        unseat(ctx, hull, 0, true);
    } else if (e->jockey().value) {
        ctx.bind_vehicle(e->jockey(), {});
        ctx.entity(id)->mob().edit_equipped().jockey = {};
    } else if (mounts::rideable(e->kind) && mounts::passengers(*e)[0] != PlayerKey{}) mounts::release(ctx, *ctx.entity(id));
}

Vec3 player_seat(const Entity& hull) {
    if (hull.is_vehicle()) return rider_feet(hull);
    return mounts::rideable(hull.kind) && mounts::adult(hull) ? mounts::seat(hull) : stacks::player_seat(hull);
}

Vec3 seat_of(const Entity& hull, const Entity& rider) {
    if (stacks::aboard(hull, rider.id)) return stacks::seat(hull, rider);
    if (hull.jockey() == rider.id) return mounts::jockey_seat(hull);
    if (hull.kind == EntityKind::minecart) return rail_passenger(hull, rider.kind);
    return boat_passenger(hull, rider.id, rider.kind);
}

bool seated(const Entity& hull, const Entity& rider) {
    const auto sits = [&](Vec3 feet) {
        return rider.position == feet || rider.position == Vec3{hull.position.x, feet.y, hull.position.z};
    };
    if (sits(seat_of(hull, rider))) return true;
    if (hull.kind != EntityKind::boat) return false;
    for (const auto bench : {Bench::alone, Bench::front, Bench::rear})
        if (sits(boat_seat(hull, rider.kind, bench))) return true;
    return false;
}

void gather(RuleContext& ctx, ChunkPos leaving) {
    const auto corner = contracts::chunk_origin(leaving);
    constexpr int reach = 1 << 20; // beyond every height an entity can have
    std::set<EntityId> boats;
    const auto bodies = ctx.entities_in_cells({corner.x, -reach, corner.z}, {corner.x + 15, reach, corner.z + 15});
    // A player does not leave the level with the column: they get off.
    for (const auto id : bodies) {
        for (const auto key : travel::seated_players(*ctx.peek_entity(id))) stacks::release(ctx, id, key, stacks::Exit::stay);
        const auto& body = *ctx.peek_entity(id);
        if (body.is_vehicle()) {
            for (auto i = body.vehicle_ride().read().seats.size(); i-- > 0;)
                if (ctx.peek_entity(id)->vehicle_ride().read().seats[i].player != PlayerKey{}) unseat(ctx, *ctx.entity(id), i, false);
        } else if (mounts::rideable(body.kind)) {
            const auto riders = mounts::passengers(body);
            for (auto i = riders.size(); i-- > 0;)
                if (riders[i] != PlayerKey{}) mounts::leave(ctx, *ctx.entity(id), riders[i], false);
        }
    }
    for (const auto id : bodies) {
        const auto hull = ctx.peek_entity(id)->kind == EntityKind::boat ? id : ctx.vehicle_of(id);
        if (hull.value && ctx.peek_entity(hull)->kind == EntityKind::boat) boats.insert(hull);
    }
    for (const auto id : boats) {
        const auto& boat = *ctx.peek_entity(id);
        const auto middle = boat.position;
        const auto home = chunk_of(block_of(middle));
        const auto seats = boat.vehicle_ride().read().seats;
        for (const auto& seat : seats) {
            const auto* rider = seat.creature.value ? ctx.peek_entity(seat.creature) : nullptr;
            if (!rider) continue;
            const auto from = chunk_of(block_of(rider->position));
            if (from == home) continue;
            const Vec3 feet{middle.x, rider->position.y, middle.z};
            ctx.record(TraceKind::entity_changed_chunk, block_of(feet), seat.creature.value, pack_chunk(from), pack_chunk(home));
            ctx.relocate_entity(seat.creature, feet);
            carry(ctx, seat.creature);
        }
    }
}

void follow(RuleContext& ctx, EntityId passenger) {
    const auto vehicle = ctx.vehicle_of(passenger);
    if (!vehicle.value) return;
    const auto* hull = ctx.peek_entity(vehicle);
    auto* body = ctx.entity(passenger);
    if (!body || !hull) return;
    const bool other = stacks::aboard(*hull, passenger);
    const bool horseman = hull->jockey() == passenger;
    if (!other && !horseman && !hull->is_vehicle()) return;
    if (!other && (horseman ? !mounts::adult(*hull) || !mounts::valid_jockey(*hull, *body) :
                    !can_sit(*body, hull->kind == EntityKind::minecart))) return unlink(ctx, passenger, false);
    const auto from = chunk_of(block_of(body->position));
    auto feet = seat_of(*hull, *body);
    // A column that is not there takes no rider: it stays over the middle.
    if (const auto at = chunk_of(block_of(feet)), home = chunk_of(block_of(hull->position)); at != home &&
        (!within_border(feet) || !ctx.chunk_generation(at))) feet.x = hull->position.x, feet.z = hull->position.z;
    // A seat at the edge of the saved range is no reason to lose its passenger.
    if (ctx.bundle().rules->id == portal_rules) feet.y = entity_height(ctx.world(), feet.y);
    else if (!ctx.world().contains_position_y(feet.y)) return unlink(ctx, passenger, false);
    const auto cell = block_of(feet);
    const auto to = chunk_of(cell);
    if (from != to) ctx.record(TraceKind::entity_changed_chunk, cell, passenger.value, pack_chunk(from), pack_chunk(to));
    clear_waypoints(*body);
    body->velocity = {};
    if (horseman && body->skeleton_family() && !body->skeleton().no_ai && !body->skeleton().no_gravity)
        body->velocity.y = -.08 * .98f;
    if ((body->kind == EntityKind::squid || body->kind == EntityKind::glow_squid) && body->mob().no_ai && !body->mob().no_gravity)
        body->velocity.y = -.08 * .98f; // own_kinds_in_carts
    // What never moves by itself keeps the flag (vehicles/things_aboard).
    if (!body->exhibition() && body->kind != EntityKind::end_crystal) body->on_ground = false;
    body->fall_distance = 0;
    // A creature looks at most 105 degrees away from the bow (vehicles/told).
    if (hull->kind == EntityKind::boat && ctx.bundle().rules->id == portal_rules)
        travel::turn(*body, excess(travel::yaw(*body), hull->boat().yaw));
    if (body->position != feet) ctx.relocate_entity(passenger, feet);
    carry(ctx, passenger);
}

void moved(RuleContext& ctx, EntityId id) {
    if (ctx.vehicle_of(id).value) return follow(ctx, id);
    auto* body = ctx.entity(id);
    if (!body) return;
    carry(ctx, id);
}

Plan interact(RuleContext& ctx, const PlayerBoat& c) {
    if (!c.valid() || ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::invalid_argument);
    const auto here = ctx.presence_of(c.player);
    const auto* player = ctx.peek_player(c.player);
    if (!here || !player || !player->avatar) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *player->avatar;
    if (a.dimension != ctx.dimension() || a.position != here->position || a.held != here->held ||
        a.sleeping_at || a.awaiting_credits || a.living.dead || !(a.living.health > 0))
        return std::unexpected(ErrorCode::not_usable);
    if (c.action == Action::place) return deploy(ctx, c, a);
    const auto* hull = ctx.peek_entity(c.target);
    if (hull && c.action == Action::leave && stacks::aboard(*hull, c.player) && a.vehicle == c.target)
        return [&ctx, c] { detach(ctx, c.player, true); };
    if (!hull || !hull->is_vehicle() || hull->returns) return std::unexpected(ErrorCode::unknown_entity);
    const bool rail = hull->kind == EntityKind::minecart;
    if (rail && (hull->minecart().load.type() != CartType::passenger ||
                 (c.action != Action::board && c.action != Action::leave && c.action != Action::rail_input)))
        return std::unexpected(ErrorCode::not_usable);
    const auto& ride = hull->vehicle_ride().read();
    if (c.action == Action::open || c.action == Action::board) {
        const auto bounds = entity_box(*hull);
        const auto eye = a.position.y + player::eyes(ctx.player_pose(c.player));
        const auto sq = [](double d) { return d*d; };
        if (sq(a.position.x - std::clamp(a.position.x, bounds.min_x, bounds.max_x)) +
            sq(eye - std::clamp(eye, bounds.min_y, bounds.max_y)) +
            sq(a.position.z - std::clamp(a.position.z, bounds.min_z, bounds.max_z)) > sq(a.game_mode == 1 ? 6. : 4.5))
            return std::unexpected(ErrorCode::out_of_reach);
        if (!rail && a.game_mode != 3 && a.held <= 8 && !here->spectator) {
            const auto slot = c.data ? offhand_slot : static_cast<std::uint8_t>(hotbar_first + a.held);
            const PlayerUseAnimal touch{c.player, c.target, c.data, true, c.action == Action::open};
            if (auto plan = leads::use(ctx, touch, *hull, slot, player->slots[slot], a.game_mode == 1))
                return std::move(*plan);
        }
        if (c.action == Action::open) {
            if (!hull->boat().chest()) return std::unexpected(ErrorCode::not_usable);
            return cart::open(ctx, c.player, c.target);
        }
        if (a.vehicle.value || a.game_mode == 3 || ride.submerged >= 60 ||
            rider_feet(*hull).y < -4096 || rider_feet(*hull).y > 4096)
            return std::unexpected(ErrorCode::not_usable);
        return seat_user(ctx, c.target, c.player);
    }
    if (a.vehicle != c.target) return std::unexpected(ErrorCode::not_usable);
    if (c.action == Action::leave) return [&ctx, c] { detach(ctx, c.player, true); };
    if (ride.seats[0].player != c.player) return std::unexpected(ErrorCode::not_usable);
    if (c.action == Action::rail_input) {
        if (!rail) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c] { ctx.entity(c.target)->minecart().input = c.data; };
    }
    if (c.action == Action::paddles) return [&ctx, c] { steer(ctx, *ctx.entity(c.target), c.data); };
    if (c.action != Action::move) return std::unexpected(ErrorCode::not_usable);
    const auto p = hull->position;
    const auto d = Vec3{c.position.x - p.x, c.position.y - p.y, c.position.z - p.z};
    if (c.position.y < -4095 || d.x*d.x + d.y*d.y + d.z*d.z > 100.) return std::unexpected(ErrorCode::out_of_reach);
    const auto steps = std::max(1, static_cast<int>(std::ceil(std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)}) * 4.)));
    for (int i = 1; i <= steps; ++i) {
        const auto t = static_cast<double>(i) / steps;
        const Vec3 feet{p.x + t*d.x, p.y + t*d.y, p.z + t*d.z};
        const auto box = physics::box_at(feet, 1.375, .5625).deflate(1.e-7);
        if (!fits(ctx, box)) return std::unexpected(ErrorCode::not_usable);
        for (const auto id : entities_intersecting(ctx, box)) {
            const auto* other = ctx.peek_entity(id);
            if (id != c.target && other && vehicle_collides(*hull, *other)) return std::unexpected(ErrorCode::not_usable);
        }
    }
    return [&ctx, c, p] {
        const auto from = chunk_of(block_of(p));
        const auto cell = block_of(c.position);
        const auto to = chunk_of(cell);
        if (from != to) ctx.record(TraceKind::entity_changed_chunk, cell, c.target.value, pack_chunk(from), pack_chunk(to));
        if (p != c.position) ctx.relocate_entity(c.target, c.position);
        const auto length = std::lround(100. * std::hypot(c.position.x - p.x, c.position.y - p.y, c.position.z - p.z));
        if (length > 0) statistics::award(ctx, ctx.player(c.player), "minecraft:boat_one_cm", static_cast<std::int32_t>(length));
        auto& boat = *ctx.entity(c.target);
        boat.boat().yaw = c.yaw;
        boat.boat().fittings.pitch = c.pitch;
        boat.on_ground = c.data;
        boat.velocity = {};
        sync(ctx, boat);
    };
}

void passengers(RuleContext& ctx, EntityId id, bool underwater, bool land) {
    auto* hull = ctx.entity(id);
    if (!hull || hull->kind != EntityKind::boat) return;
    auto& payload = hull->boat();
    auto& saved = payload.ride;
    if (underwater) {
        auto& r = saved.edit();
        if (r.submerged < 60 && ++r.submerged == 60) {
            unseat(ctx, *hull, 1, true);
            unseat(ctx, *hull, 0, true);
        }
    } else if (saved.read().submerged) saved.edit().submerged = 0;
    if (saved.read().seats[0].occupied()) sync(ctx, *hull);
    if (saved.read().paddles) {
        auto& r = saved.edit();
        for (unsigned hand = 0; hand < 2; ++hand) {
            if (!(r.paddles & (1U << hand))) continue;
            auto& t = r.strokes[hand];
            if (t == 1 && !payload.fittings.silent && (land || payload.status != 5)) {
                const auto angle = payload.yaw * std::numbers::pi / 180.;
                const auto sign = hand ? -1. : 1.;
                const auto pos = hull->position;
                projectile_sound(ctx, land ? TraceKind::boat_paddle_land : TraceKind::boat_paddle_water,
                                 id, {pos.x + sign * std::cos(angle), pos.y, pos.z + sign * std::sin(angle)},
                                 .8f + .4f * ctx.random_float());
            }
            t = static_cast<std::uint8_t>((t + 1) & 15);
        }
    }
}

bool pick_up(RuleContext& ctx, EntityId id, EntityId candidate, bool underwater) {
    auto* hull = ctx.entity(id);
    if (!hull || hull->kind != EntityKind::boat) return false;
    auto& payload = hull->boat();
    auto& saved = payload.ride;
    if (underwater || saved.read().seats[0].player != PlayerKey{} || !hull->aboard.read().seats.empty() ||
        saved.read().seats[payload.chest() ? 0 : 1].occupied()) return false;
    const auto* other = ctx.peek_entity(candidate);
    if (!other || other->returns || other->leash() || !can_board(*other) || stacks::beneath(ctx, candidate, id)) return false;
    const auto index = static_cast<std::size_t>(saved.read().seats[0].occupied());
    saved.edit().seats[index].creature = candidate;
    ctx.bind_vehicle(candidate, id);
    ctx.record(TraceKind::boat_pickup, block_of(hull->position), id.value, candidate.value);
    follow(ctx, candidate);
    return true;
}

bool pushable(const Entity& e) {
    if (e.returns || e.kind == EntityKind::armor_stand || e.kind == EntityKind::bat) return false;
    if (animal_species(e.kind)) return !e.animal().injury.dead(e.kind);
    if (e.kind == EntityKind::endermite) return e.endermite().health > 0;
    if (e.undead_family()) return e.undead().health > 0;
    if (e.fish_family()) return e.fish().health > 0;
    return e.has_ground_body() && e.hostile_mob().health > 0;
}

bool stops(RuleContext& ctx, const Entity& mover, const Entity& creature) {
    return mover.is_vehicle() && ctx.bundle().rules->id == portal_rules && pushable(creature) &&
           ctx.vehicle_of(creature.id) != mover.id;
}

// Carts take boats along too, with everyone in them (vehicles/pickup).
bool rides_rails(const Entity& e) {
    return !e.returns && !e.leash() && (e.kind == EntityKind::boat || can_board(e, true));
}

void rail_seat(RuleContext& ctx, EntityId id, bool eject, bool fast) {
    const auto* body = ctx.peek_entity(id);
    if (!body || body->kind != EntityKind::minecart || body->minecart().load.type() != CartType::passenger) return;
    if (body->vehicle_ride().read().seats[0].occupied() || !body->aboard.read().seats.empty()) {
        auto& car = *ctx.entity(id);
        if (eject) {
            unseat(ctx, car, 0, true);
            stacks::release_all(ctx, id, stacks::Exit::beside);
        }
        else sync(ctx, car);
        return;
    }
    if (eject || (!cart::improved(ctx) && !fast)) return;
    const auto area = entity_box(*body).inflate(.2, 0., .2);
    const auto pos = block_of(body->position);
    for (auto rider : all_in_section_order(ctx, entities_intersecting(ctx, area))) {
        if (rider == id || ctx.vehicle_of(rider).value) continue;
        const auto* other = ctx.peek_entity(rider);
        if (!other || !rides_rails(*other) || stacks::beneath(ctx, rider, id)) continue;
        if (other->kind == EntityKind::boat) {
            const auto plan = stacks::mount(ctx, id, rider);
            if (!plan) continue;
            (*plan)();
            return;
        }
        ctx.entity(id)->vehicle_ride().edit().seats[0].creature = rider;
        ctx.bind_vehicle(rider, id);
        ctx.record(TraceKind::boat_pickup, pos, id.value, rider.value);
        follow(ctx, rider);
        return;
    }
}

std::vector<Entity> parking(RuleContext& ctx, const CommandBody& body) {
    const auto* leaving = contracts::get_if<PlayerPresence>(&body);
    if (!leaving || leaving->present) return {};
    const auto* owner = ctx.peek_player(leaving->player);
    if (!owner || !owner->avatar || !owner->avatar->vehicle.value || owner->avatar->living.dead ||
        owner->avatar->dimension != ctx.dimension()) return {};
    const auto* direct = ctx.peek_entity(owner->avatar->vehicle);
    if (!direct || direct->returns || owner->avatar->position != player_seat(*direct)) return {};
    auto root = direct->id;
    while (ctx.vehicle_of(root).value) root = ctx.vehicle_of(root);
    const auto bodies = stacks::walk(*ctx.peek_entity(root), [&](EntityId id) { return ctx.peek_entity(id); });
    // Any second player keeps all of it in the world.
    if (stacks::leaving(bodies).player != owner->player) return {};
    std::vector<Entity> group;
    for (const auto* body : bodies) {
        if (mounts::rideable(body->kind) && mounts::passengers(*body)[0] != PlayerKey{} && !mounts::adult(*body)) return {};
        if (body->is_vehicle())
            for (const auto& seat : body->vehicle_ride().read().seats)
                if (const auto* rider = ctx.peek_entity(seat.creature); seat.creature.value && !can_sit(*rider)) return {};
        group.push_back(*body);
    }
    return group;
}

namespace {
// Puts other ids on the seats of a stack.
void rename_seats(std::vector<Entity>& group, const std::function<EntityId(EntityId)>& fresh) {
    for (auto& body : group) {
        const auto rename = [&](EntityId& id) { if (id.value) id = fresh(id); };
        if (body.is_vehicle()) for (auto& seat : body.vehicle_ride().edit().seats) rename(seat.creature);
        else if (body.jockey().value) rename(body.mob().edit_equipped().jockey);
        if (!body.aboard.read().seats.empty()) for (auto& seat : body.aboard.edit().seats) rename(seat.creature);
    }
}

// From the ids of the bodies to their places, counted from 1.
void seat_by_place(std::vector<Entity>& group) {
    std::map<EntityId, EntityId> places;
    for (std::size_t i = 0; i != group.size(); ++i) places.emplace(group[i].id, EntityId{i + 1});
    rename_seats(group, [&](EntityId id) { return places.at(id); });
}

std::vector<const Entity*> pointers(const std::vector<Entity>& group) {
    std::vector<const Entity*> out;
    for (const auto& body : group) out.push_back(&body);
    return out;
}
} // namespace

void number_stack(std::vector<Entity>& group) {
    seat_by_place(group);
    for (std::size_t i = 0; i != group.size(); ++i) group[i].id = {i + 1};
}

void park(RuleContext& ctx, PlayerKey key, std::vector<Entity> group, const std::function<void(EntityId)>& take) {
    if (group.empty()) return;
    for (auto& body : group) {
        if (body.is_vehicle()) {
            if (body.kind == EntityKind::minecart) body.minecart().input = 0;
            auto& ride = body.vehicle_ride().edit();
            ride.strokes = {};
            ride.paddles = 0;
        } else if (mounts::rideable(body.kind) && body.kind != EntityKind::pig) { // a pig keeps none of this
            auto& state = body.mob().edit_equipped();
            state.mate = {};
            state.courtship = state.jump = 0;
            state.saddled_jump = false;
        }
    }
    // Move the records to private IDs, without retiring their UUIDs or scores.
    std::uint64_t next = 1;
    seat_by_place(group);
    for (auto& body : group) {
        take(body.id);
        ctx.record(TraceKind::entity_removed, block_of(body.position), body.id.value,
                   static_cast<std::uint64_t>(RemovalReason::unloaded));
        body.id = {next++};
    }
    // Parked riders wait over the middle, in the one column that is held for
    // their return. Their next turn seats them.
    for (auto& body : group) body.position.x = group[0].position.x, body.position.z = group[0].position.z;
    ctx.player(key).saved_boat = std::move(group);
}

bool hold_root(TicketSet& tickets, ChunkPos column, DimensionId level, Tick now, const RuleLimits& limits) {
    // Sessions normally supply a loading ticket. A bare recorded resume
    // still needs the one column for the turn that inserts the passengers.
    for (const auto& ticket : tickets.list())
        if (ticket.dimension == level && ticket.loads() && ticket.level <= 33 &&
            (!ticket.expires || ticket.expires > now) &&
            chebyshev_distance(column, ticket.center) <= ticket.reach()) return true;
    return hold_column(tickets, column, level, now, limits);
}

bool hold_column(TicketSet& tickets, ChunkPos column, DimensionId level, Tick now, const RuleLimits& limits) {
    std::uint32_t free = 2;
    for (const auto& ticket : tickets.list()) {
        if (free == ticket.id) {
            if (free == UINT32_MAX) return false;
            ++free;
        }
    }
    return now != UINT64_MAX &&
           tickets.add({free, column, 0, TicketType::post_teleport, 33, 1}, level, now, limits).has_value();
}

// A parked body comes back like one from its column: under a new number and
// with clocks that count from there, those of its attackers included.
void renew_parked(Entity& body, const VersionBundle& bundle, std::uint64_t& next) {
    body.id = {next++};
    restart_entity_clock(body, bundle);
}

namespace {
// Whether the player still sits where their vehicle comes back. They are not
// linked to it before it is in the world, so that whatever happens to them
// until then needs to know nothing about it.
// `hull` is what the player rides directly.
bool awaits(const PlayerInventory& player, const Entity& hull, DimensionId host) {
    const auto& a = player.avatar;
    return a && a->dimension == host && a->position == player_seat(hull) && !a->living.dead && a->game_mode != 3 &&
           !a->vehicle.value && !a->sleeping_at && !a->awaiting_credits;
}

void clear_players(Entity& hull) {
    if (!hull.aboard.read().seats.empty())
        std::erase_if(hull.aboard.edit().seats, [](const auto& seat) { return seat.player != PlayerKey{}; });
    if (!hull.is_vehicle()) {
        if (mounts::rideable(hull.kind)) mounts::set_driver(hull, {});
        return;
    }
    auto& seats = hull.vehicle_ride().edit().seats;
    for (auto& seat : seats)
        if (seat.player != PlayerKey{}) seat = {};
    if (!seats[0].occupied()) std::swap(seats[0], seats[1]);
}
} // namespace

std::optional<Stray> left_behind(RuleContext& ctx, const CommandBody& body, const std::map<PlayerKey, DimensionId>& returning) {
    PlayerKey key;
    if (const auto* p = contracts::get_if<PlayerPresence>(&body)) key = p->player;
    else if (const auto* r = contracts::get_if<contracts::PlayerResume>(&body)) key = r->player;
    else if (const auto* r = contracts::get_if<contracts::PlayerRespawn>(&body)) key = r->player;
    const auto it = returning.find(key);
    const auto* owner = ctx.peek_player(key);
    if (it == returning.end() || !owner || owner->saved_boat.empty()) return {};
    const auto* direct = stacks::only_player(pointers(owner->saved_boat)).carrier;
    if (direct && awaits(*owner, *direct, it->second)) return {};
    Stray stray{it->second, std::exchange(ctx.player(key).saved_boat, {})};
    for (auto& body : stray.group) clear_players(body);
    return stray;
}

std::vector<Entity> resume_root(std::vector<Entity> group, std::uint64_t& next, const VersionBundle& bundle) {
    if (group.size() > UINT64_MAX - next) throw std::overflow_error("boat return exhausted");
    rename_seats(group, [&](EntityId place) { return EntityId{next + place.value - 1}; });
    for (auto& e : group) renew_parked(e, bundle, next);
    for (auto& hull : group) if (hull.is_vehicle()) {
        auto& seats = hull.vehicle_ride().edit().seats;
        if (seats[0].creature.value && seats[1].player != PlayerKey{}) std::swap(seats[0], seats[1]);
    }
    return group;
}

void seat_returned(RuleContext& ctx, Entity& hull) {
    const auto riders = travel::seated_players(hull);
    if (riders.empty()) return;
    const auto* owner = ctx.peek_player(riders.front());
    if (owner && ctx.presence_of(riders.front()) && awaits(*owner, hull, ctx.dimension())) ctx.player(riders.front()).avatar->vehicle = hull.id;
    else clear_players(hull);
}

bool valid_parked(const PlayerInventory& owner) {
    const auto& group = owner.saved_boat;
    if (group.empty()) return true;
    if (!owner.avatar || owner.avatar->vehicle.value || owner.avatar->living.dead ||
        owner.avatar->awaiting_credits || owner.avatar->sleeping_at || owner.avatar->game_mode == 3 ||
        group.size() > RiderList::most || owner.player == PlayerKey{}) return false;
    for (std::size_t i = 0; i != group.size(); ++i) {
        const auto& e = group[i];
        if (e.id.value != i + 1 || e.returns || !e.matches_kind() || e.uuid == entity::Uuid{} ||
            !within_border(e.position) || !valid_velocity(e.velocity) || entity_payload_fault(e) ||
            e.own_random >> 48 || (!e.seeded && e.own_random)) return false;
    }
    const auto bodies = stacks::walk(group.front(), [&](EntityId id) {
        return id.value && id.value <= group.size() ? &group[id.value - 1] : nullptr; });
    if (bodies.size() != group.size()) return false;
    // In the order of the walk, so nobody rides twice or is left out.
    for (std::size_t i = 0; i != group.size(); ++i) if (bodies[i] != &group[i]) return false;
    const auto seated = stacks::only_player(bodies);
    if (seated.player != owner.player || owner.avatar->position != player_seat(*seated.carrier)) return false;
    for (const auto& hull : group) {
        if (hull.position.x != group.front().position.x || hull.position.z != group.front().position.z ||
            (!hull.aboard.read().seats.empty() && !stacks::carries(hull))) return false;
        if (mounts::rideable(hull.kind)) {
            if (mounts::passengers(hull)[0] != PlayerKey{} &&
                (!mounts::adult(hull) || (hull.kind != EntityKind::pig && hull.mob().equipped().mate.value))) return false;
            continue;
        }
        if (!hull.is_vehicle()) continue;
        if (hull.kind == EntityKind::minecart && hull.minecart().input) return false;
        const auto& ride = hull.vehicle_ride().read();
        if (!ride.valid(hull.kind == EntityKind::minecart || hull.boat().chest()) || ride.paddles || ride.submerged >= 60) return false;
        for (const auto& seat : ride.seats)
            if (seat.creature.value && !can_sit(group[seat.creature.value - 1], hull.kind == EntityKind::minecart)) return false;
    }
    return true;
}

namespace {
// Whether the player knows of the seat that the vehicle has for them.
bool carries(const WorldDump& world, const LevelDump& level, const Entity& hull, PlayerKey key) {
    const auto presence = std::ranges::find(level.presences, key, &Presence::player);
    const auto player = std::ranges::lower_bound(world.players, key, {}, &PlayerInventory::player);
    return player != world.players.end() && player->player == key && player->avatar &&
           presence != level.presences.end() && !presence->spectator && !hull.returns &&
           player->avatar->vehicle == hull.id && player->avatar->dimension == level.dimension &&
           player->avatar->position == player_seat(hull);
}
} // namespace

std::vector<std::string> mend_links(WorldDump& world) {
    std::vector<std::string> mended;
    std::set<PlayerKey> seated;
    const auto stays = [&](const LevelDump& level, const Entity& hull, PlayerKey key) {
        if (carries(world, level, hull, key) && seated.insert(key).second) return true;
        const auto at = block_of(hull.position);
        mended.push_back(std::format("{} at {} {} {} had a rider who is not on it", entity_kind_name(hull.kind), at.x, at.y, at.z));
        return false;
    };
    for (auto& level : world.levels) {
        for (auto& hull : level.entities) {
            if (!hull.matches_kind()) continue;
            if (hull.is_vehicle()) {
                for (auto i = hull.vehicle_ride().read().seats.size(); i-- > 0;)
                    if (const auto key = hull.vehicle_ride().read().seats[i].player; key != PlayerKey{} && !stays(level, hull, key))
                        hull.vehicle_ride().edit().vacate(i);
            } else if (mounts::rideable(hull.kind)) {
                const auto riders = mounts::passengers(hull);
                for (auto i = riders.size(); i-- > 0;)
                    if (riders[i] != PlayerKey{} && !stays(level, hull, riders[i])) mounts::vacate(hull, i);
            }
            if (std::ranges::any_of(hull.aboard.read().seats, [](const auto& seat) { return seat.player != PlayerKey{}; }))
                std::erase_if(hull.aboard.edit().seats, [&](const auto& seat) {
                    return seat.player != PlayerKey{} && !stays(level, hull, seat.player); });
        }
    }
    for (auto& player : world.players)
        if (player.avatar && player.avatar->vehicle.value && !seated.contains(player.player)) {
            player.avatar->vehicle = {};
            mended.push_back("a player rode something that is not there");
        }
    return mended;
}

// A mount that a command killed or made young lets its riders go in its next
// turn, which a column that has just come back does not give it at once.
bool valid_links(const WorldDump& world) {
    std::set<PlayerKey> seated;
    std::set<EntityId> carried;
    for (const auto& level : world.levels) {
        std::map<EntityId, EntityId> carriers;
        for (const auto& boat : level.entities)
            for (const auto rider : travel::riders(boat)) if (!carriers.emplace(rider, boat.id).second) return false;
        // Nobody carries what it rides.
        for (const auto& [rider, carrier] : carriers) {
            auto at = carrier;
            for (std::size_t steps = 0; carriers.contains(at); at = carriers.at(at))
                if (++steps >= RiderList::deepest) return false;
        }
        for (const auto& boat : level.entities) {
            for (const auto& seat : boat.aboard.read().seats) {
                if (!boat.matches_kind() || !stacks::carries(boat)) return false;
                if (seat.player != PlayerKey{}) {
                    if (!carries(world, level, boat, seat.player) || !seated.insert(seat.player).second) return false;
                    continue;
                }
                // They leave and return together, in one column.
                const auto it = std::ranges::lower_bound(level.entities, seat.creature, {}, &Entity::id);
                if (it == level.entities.end() || it->id != seat.creature || !it->matches_kind() ||
                    it->returns != boat.returns || !carried.insert(seat.creature).second ||
                    chunk_of(block_of(it->position)) != chunk_of(block_of(boat.position))) return false;
            }
            if (mounts::rideable(boat.kind) || boat.kind == EntityKind::ravager) {
                if (!boat.matches_kind()) return false;
                if (const auto rider = boat.jockey(); rider.value) {
                    const auto it = std::ranges::lower_bound(level.entities, rider, {}, &Entity::id);
                    if (it == level.entities.end() || it->id != rider || !it->matches_kind() ||
                        it->returns != boat.returns || !mounts::jockey_kinds(boat.kind, *it) ||
                        !carried.insert(rider).second ||
                        it->position != mounts::jockey_seat(boat)) return false;
                }
                for (auto key : mounts::passengers(boat))
                    if (key != PlayerKey{} && (!carries(world, level, boat, key) || !seated.insert(key).second))
                        return false;
                continue;
            }
            if (!boat.is_vehicle()) continue;
            if (!boat.matches_kind()) return false;
            const auto& ride = boat.vehicle_ride().read();
            const bool rail = boat.kind == EntityKind::minecart;
            if (rail ? !boat.minecart().valid_seat() : !ride.valid(boat.boat().chest())) return false;
            for (const auto& seat : ride.seats) {
                if (seat.player != PlayerKey{} && (!carries(world, level, boat, seat.player) || !seated.insert(seat.player).second))
                    return false;
                if (seat.creature.value) {
                    const auto it = std::ranges::lower_bound(level.entities, seat.creature, {}, &Entity::id);
                    if (it == level.entities.end() || it->id != seat.creature || !it->matches_kind() ||
                        it->returns != boat.returns || !can_sit(*it, rail) || !carried.insert(seat.creature).second ||
                        std::abs(it->position.x - boat.position.x) > (rail ? 0. : 1.) ||
                        std::abs(it->position.z - boat.position.z) > (rail ? 0. : 1.)) return false;
                    // They leave and return together (gather).
                    const auto home = chunk_of(block_of(boat.position)), seat_column = chunk_of(block_of(it->position));
                    if (home != seat_column && (boat.returns || std::ranges::count_if(level.chunks, [&](const auto& c) {
                            return (c.pos == home || c.pos == seat_column) && c.level != ChunkLevel::unloaded; }) != 2)) return false;
                }
            }
        }
    }
    for (const auto& player : world.players)
        if (player.avatar && player.avatar->vehicle.value && !seated.contains(player.player)) return false;
    return true;
}
} // namespace circuit::gameplay::detail::boats
