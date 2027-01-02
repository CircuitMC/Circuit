// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "mount.hpp"
#include "boat.hpp"
#include "rider_stack.hpp"
#include "statistics.hpp"
#include "fall.hpp"
#include "player_internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include "internal.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;
using Action = PlayerMount::Action;

// The server's rider position and the per-seat attachment sent at
// boarding are different for camels. Both passengers share these feet.
Vec3 seat(const Entity& body) {
    auto feet = body.position;
    if (body.kind == EntityKind::pig) feet.y += .9f - .63125;
    else if (body.kind == EntityKind::happy_ghast) feet.y += 3.4;
    else if (body.kind == EntityKind::strider) feet.y += 1.7f - .6;
    else if (body.kind == EntityKind::horse) feet.y += 1.6f - .75625;
    else if (body.kind == EntityKind::donkey) feet.y += 1.5f - .3875000476837158 - .6;
    else if (body.kind == EntityKind::mule) feet.y += 1.6f - .3875000476837158 - .6;
    else if (undead_horse(body.kind)) feet.y += 1.6f - .88125;
    else if (llama_kind(body.kind)) feet.y = (feet.y + 1.37) - .6;
    else feet.y += std::get<MountData>(body.mob().equipped().profile.data).last_pose < 0
                       ? .17000010013580322 : 1.4;
    return feet;
}

namespace {
bool ready(const Entity& e) {
    const auto& profile = e.mob().equipped().profile;
    return !profile.young() && (e.kind == EntityKind::camel || std::get<MountData>(profile.data).tame);
}

bool passable(RuleContext& ctx, const physics::Aabb& box) {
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

// Without a shape it is a player who gets off. They go down on their knees
// where they cannot stand: beside a pig only when neither side lets them
// stand, beside a strider at once (vehicles/exits).
Vec3 exit_feet(RuleContext& ctx, const Entity& body, const physics::Aabb* shape = nullptr) {
    if (body.kind == EntityKind::happy_ghast)
        return {body.position.x, body.position.y + 4., body.position.z};
    const auto box = entity_box(body);
    const bool pig = body.kind == EntityKind::pig;
    const auto yaw = pig ? body.animal_traits().body_yaw(body.animal().activity.yaw) : body.hostile_mob().yaw;
    const bool strider = body.kind == EntityKind::strider;
    const auto radius = pig || strider ? 1. : (static_cast<double>(ground_body(body).width) + .6f + 1.e-5f) / 2.;
    const auto origin = body.position;
    std::vector<physics::Aabb> shapes{shape ? *shape : player::body({})}; // then crouching and crawling
    if (!shape && (pig || strider)) for (const auto pose : {5, 3}) shapes.push_back(player::body({}, pose));
    constexpr std::array<float, 5> offsets{0, -22.5f, 22.5f, -45.f, 45.f};
    for (std::size_t round = 0; round < (strider ? 1 : shapes.size()); ++round)
    for (std::size_t i = 0; i < (strider ? offsets.size() : 2); ++i) {
        const auto turn = strider ? offsets[i] : i ? -90.f : 90.f;
        const auto angle = ((pig ? std::round(yaw / 90.) * 90. : yaw) + turn) * std::numbers::pi / 180.;
        const auto dx = -std::sin(angle), dz = std::cos(angle);
        const auto span = radius / std::max(std::abs(dx), std::abs(dz));
        Vec3 target{origin.x + dx * span, origin.y, origin.z + dz * span};
        if (pig) {
            target.x = std::floor(origin.x) + .5 + std::round(dx);
            target.z = std::floor(origin.z) + .5 + std::round(dz);
        }
        if (strider) {
            target.x = std::floor(target.x) + .5;
            target.z = std::floor(target.z) + .5;
        }
        if (!within_border(target)) continue;
        auto cell = block_of(target).relative(Direction::down);
        for (; cell.y <= box.max_y + .75; ++cell.y) {
            const auto block = ctx.block(cell);
            if (block.is_unloaded()) continue;
            double floor = 0.;
            for (const auto& b : physics::collision_boxes(block, ctx.bundle().schema.content_release))
                floor = std::max(floor, b.max_y);
            if (floor <= 0 || cell.y + floor > box.max_y + .75) continue;
            target.y = cell.y + floor;
            for (const auto& one : strider ? std::span(shapes) : std::span(shapes).subspan(round, 1)) {
                if (strider && in_lava(ctx, one.move(target))) continue;
                if (passable(ctx, one.move(target))) return target;
            }
        }
    }
    return pig || strider ? Vec3{origin.x, box.max_y, origin.z} : origin;
}
} // namespace

Vec3 exit_place(RuleContext& ctx, const Entity& body, const physics::Aabb* shape) { return exit_feet(ctx, body, shape); }

// The next rider moves up.
void vacate(Entity& body, std::size_t seat) {
    if (body.kind == EntityKind::pig) return set_driver(body, {});
    auto& a = body.mob().edit_equipped();
    if (!seat) {
        a.saddled_jump = false;
        a.jump = 0;
    }
    const auto left = a.riders.begin() + static_cast<std::ptrdiff_t>(seat);
    std::move(left + 1, a.riders.end(), left);
    a.riders.back() = {};
}

void leave(RuleContext& ctx, Entity& body, PlayerKey key, bool dismount) {
    if (key == PlayerKey{}) return;
    const auto riders = passengers(body);
    const auto seat = std::ranges::find(riders, key);
    if (seat == riders.end()) return;
    vacate(body, static_cast<std::size_t>(seat - riders.begin()));
    if (body.kind != EntityKind::pig) {
        auto& a = body.mob().edit_equipped();
        if (body.kind == EntityKind::happy_ghast) {
            if (dismount) std::get<HappyGhastData>(a.profile.data).still = 10;
            if (a.riders[0] == PlayerKey{}) {
                a.descending = dismount && !body.mob().no_ai;
                sound(ctx, body, TraceKind::goggles_up);
            }
        }
    }
    const auto* inv = ctx.peek_player(key);
    if (inv && inv->avatar && inv->avatar->vehicle == body.id) {
        auto& owner = *ctx.player(key).avatar;
        owner.vehicle = {};
        if (dismount && !owner.living.dead && owner.dimension == ctx.dimension()) {
            owner.position = exit_feet(ctx, body);
            owner.on_ground = false;
            owner.fall_distance = 0;
            ctx.relocate_player(key, owner.position);
            vibration::player_event(ctx, vibration::Event::entity_dismount, body.position, key);
        }
    }
    ctx.record(TraceKind::mount_leave, block_of(body.position), body.id.value, key.hi, key.lo);
}

void release(RuleContext& ctx, Entity& body) {
    const auto seats = passengers(body);
    for (auto i = seats.size(); i-- > 0;) leave(ctx, body, seats[i], true);
}

void sync(RuleContext& ctx, Entity& body) {
    if (const auto rider = body.jockey(); rider.value) {
        boats::follow(ctx, rider);
        return;
    }
    const auto riders = passengers(body);
    if (riders[0] == PlayerKey{}) return;
    const auto position = seat(body);
    if (!adult(body) || position.y > 4096 || position.y < -4096) {
        release(ctx, body);
        return;
    }
    for (auto key : riders) {
        if (key == PlayerKey{}) break;
        const auto* inv = ctx.peek_player(key);
        if (!inv || !inv->avatar || inv->avatar->vehicle != body.id || inv->avatar->living.dead ||
            inv->avatar->dimension != ctx.dimension() || !ctx.presence_of(key)) {
            leave(ctx, body, key, false);
            continue;
        }
        if (inv->avatar->position != position) {
            ctx.player(key).avatar->position = position;
            ctx.relocate_player(key, position);
        }
    }
}

// The earlier horse family transfers its reduced damage. The later
// release uses the passenger's own safe distance once the mount takes
// a damaging landing. Snapshot both seats before a death can move them.
void fall(RuleContext& ctx, Riders riders, double distance, float transferred) {
    const bool last = ctx.bundle().rules->falls == FallDistance::with_landing;
    for (const auto key : riders) {
        if (key == PlayerKey{}) continue;
        const auto* inv = ctx.peek_player(key);
        if (!inv || !inv->avatar || inv->avatar->living.dead || !ctx.presence_of(key) ||
            ctx.dimension() != inv->avatar->dimension || !survival_like(inv->avatar->game_mode)) continue;
        const auto safe = living::attribute(inv->avatar->living, attributes::Attribute::safe_fall_distance);
        const auto amount = !last && transferred > 0 ? transferred :
            static_cast<float>(fall_points(static_cast<float>(distance), safe, last,
                                          living::attribute(inv->avatar->living, attributes::Attribute::fall_damage_multiplier)));
        if (!(amount > 0)) continue;
        auto& owner = ctx.player(key);
        auto& avatar = *owner.avatar;
        if (player::hit(ctx, owner, avatar, Harm::fall, amount, false, distance).lethal) {
            player_death(ctx, key, avatar);
            ctx.remove_dead_player(key);
        }
    }
}

// Both counters run with AI disabled. The skeleton trap survives
// turn 18000, while the merchant's animal vanishes on reaching zero.
bool expires(RuleContext& ctx, Entity& e) {
    if ((e.kind != EntityKind::skeleton_horse && e.kind != EntityKind::trader_llama) ||
        !e.mob().health) return false;
    auto& h = std::get<MountData>(e.mob().edit_equipped().profile.data);
    if (h.trap) {
        if (h.trap_age >= 18000) return true;
        ++h.trap_age;
    }
    if (e.kind != EntityKind::trader_llama || h.tame || e.mob().equipped().riders[0] != PlayerKey{}) return false;
    if (const auto* link = e.leash()) {
        if (link->fence) return false;
        const auto* holder = ctx.find_leash_holder(link->holder);
        if (!holder || holder->kind != EntityKind::wandering_trader) return false;
        const auto& trader = contracts::wildlife::as<contracts::wildlife::WanderingTrader>(
            holder->mob().equipped().profile);
        if (trader.despawn <= 1) return true;
        h.despawn = trader.despawn - 1;
        return false;
    }
    return !h.despawn || !--h.despawn;
}

void advance(RuleContext& ctx, Entity& body) {
    auto& m = body.mob();
    if (!(m.health > 0)) return;
    auto& a = m.edit_equipped();
    auto& h = std::get<MountData>(a.profile.data);
    const bool camel = body.kind == EntityKind::camel;
    const bool ridden = a.riders[0] != PlayerKey{};
    if (a.dash && !--a.dash) sound(ctx, body, TraceKind::camel_dash_ready);
    if (a.saddled_jump && (equipped(body, 0).empty() ||
        (camel ? (!a.dash || (a.dash < 50 && body.on_ground)) : !a.rear))) {
        a.saddled_jump = false;
        a.jump = 0;
    }
    if (m.no_ai) return;
    auto random = own_random(body);
    if (camel) {
        // A negative transition time represents the sitting pose. Never
        // stand through a solid block, even when the player is steering.
        const auto now = static_cast<std::int64_t>(std::min<Tick>(ctx.now(), INT64_MAX));
        const bool sitting = h.last_pose < 0;
        const bool old = sitting ? h.last_pose >= 400 - now : h.last_pose <= now - 400;
        if (old && !ridden && !a.dash && body.on_ground && !a.profile.love && !a.profile.young() &&
            !random.next_int(200) && (!sitting ||
            passable(ctx, physics::box_at(body.position, 1.7f, 2.375f).deflate(1.e-7)))) {
            h.last_pose = sitting ? now : -now;
            sound(ctx, body, sitting ? TraceKind::camel_stand : TraceKind::camel_sit);
        }
        keep_random(body, random);
        return;
    }
    if (!ridden) {
        if (undead_horse(body.kind) || llama_kind(body.kind)) return;
        if (body.on_ground && !h.eating && !a.rear && !a.profile.love && !random.next_int(300)) {
            const auto floor = block_of(body.position).relative(Direction::down);
            const auto state = physics::registry_state_of(ctx.block(floor));
            if (state) {
                const auto block = registry::block_of(*state);
                if (block && registry::game_name(*block) == "grass_block") {
                    a.graze = 50;
                    h.eating = true;
                }
            }
        }
        keep_random(body, random);
        return;
    }
    if (h.tame || undead_horse(body.kind)) return;
    const auto attempt = !random.next_int(50);
    const auto success = attempt && random.next_int(100) < h.temper;
    keep_random(body, random);
    if (!attempt) return;
    if (success) {
        h.owner = a.riders[0];
        h.tame = true;
        status(ctx, body, 7);
        ctx.credit(h.owner, criteria::about("minecraft:tame_animal", body));
    } else {
        h.temper = static_cast<std::uint8_t>(std::min(100, h.temper + 5));
        release(ctx, body);
        a.rear = 20;
        a.mouth = 30;
        sound(ctx, body, TraceKind::horse_angry);
        status(ctx, body, 6);
    }
}

Plan board(RuleContext& ctx, const Entity& body, PlayerKey key) {
    const auto* inv = ctx.peek_player(key);
    if (body.jockey().value || !body.aboard.read().seats.empty()) return std::unexpected(ErrorCode::not_usable);
    const auto seats = passengers(body);
    const bool flying = body.kind == EntityKind::happy_ghast;
    const auto capacity = flying ? seats.size() : body.kind == EntityKind::camel ? 2u : 1u;
    const auto index = static_cast<std::size_t>(std::ranges::find(seats, PlayerKey{}) - seats.begin());
    const auto feet = seat(body);
    if (undead_horse(body.kind) && !std::get<MountData>(body.mob().equipped().profile.data).tame)
        return std::unexpected(ErrorCode::not_usable);
    if (!inv || !inv->avatar || inv->avatar->vehicle.value || inv->avatar->game_mode == 3 ||
        !ctx.presence_of(key) || ctx.vehicle_of(body.id).value || !adult(body) ||
        body.returns || (rod_mount(body.kind) && equipped(body, 0).empty()) || feet.y > 4096 || feet.y < -4096 ||
        index >= capacity || std::ranges::find(seats, key) != seats.end() ||
        (flying && !harness(equipped(body, 1).item)))
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, key, index, id = body.id] {
        auto& e = *ctx.entity(id);
        if (rod_mount(e.kind)) {
            set_driver(e, key);
            if (e.kind == EntityKind::strider) {
                auto& m = e.mob().edit_equipped();
                m.mate = {};
                m.courtship = 0;
            }
        }
        else {
            auto& gear = e.mob().edit_equipped();
            gear.riders[index] = key;
            gear.graze = gear.rear = 0;
            if (e.kind == EntityKind::happy_ghast) {
                gear.flight_goal.reset();
                gear.flight_delay = 0;
                gear.descending = false;
                std::get<HappyGhastData>(gear.profile.data).still = 0;
                if (!index) sound(ctx, e, TraceKind::goggles_down);
            } else std::get<MountData>(gear.profile.data).eating = false;
        }
        auto& owner = *ctx.player(key).avatar;
        owner.clear_motion();
        owner.fall_distance = 0;
        owner.on_ground = false;
        owner.vehicle = id;
        sync(ctx, e);
        stacks::sync(ctx, e.id);
        ctx.record(TraceKind::mount_board, block_of(e.position), id.value, key.hi, key.lo);
        vibration::player_event(ctx, vibration::Event::entity_mount, e.position, key);
    };
}

bool accessible(RuleContext& ctx, PlayerKey key, EntityId id, bool creative) {
    const auto* inv = ctx.peek_player(key);
    const auto present = ctx.presence_of(key);
    const auto* body = ctx.peek_entity(id);
    if (!body || !mount(body->kind) || body->jockey().value || body->returns || !(body->mob().health > 0) || !ready(*body) ||
        !inv || !inv->avatar || !present || present->spectator || present->position != inv->avatar->position ||
        !(inv->avatar->living.health > 0) || ctx.bundle().rules->id != portal_rules) return false;
    const auto& avatar = *inv->avatar;
    if (avatar.living.dead || avatar.dimension != ctx.dimension() || avatar.game_mode == 3 ||
        avatar.awaiting_credits || avatar.sleeping_at || (avatar.game_mode == 1) != creative) return false;
    const auto p = avatar.position, q = body->position;
    const auto sq = [](double x) { return x*x; };
    return avatar.vehicle == id || sq(p.x - q.x) + sq(p.y - q.y) + sq(p.z - q.z) < 64.;
}

Plan ride(RuleContext& ctx, const PlayerMount& c) {
    if (!c.valid() || ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::invalid_argument);
    const auto here = ctx.presence_of(c.player);
    const auto* player = ctx.peek_player(c.player);
    if (!here || !player || !player->avatar) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *player->avatar;
    if (a.dimension != ctx.dimension() || a.position != here->position || a.held != here->held ||
        a.sleeping_at || a.awaiting_credits || a.living.dead || !(a.living.health > 0))
        return std::unexpected(ErrorCode::not_usable);
    if (a.vehicle != c.target) return std::unexpected(ErrorCode::not_usable);
    const auto* hull = ctx.peek_entity(c.target);
    if (!hull || !rideable(hull->kind) || hull->returns) return std::unexpected(ErrorCode::unknown_entity);
    if (c.action == Action::leave && stacks::aboard(*hull, c.player))
        return [&ctx, c] { stacks::release(ctx, c.target, c.player, stacks::Exit::beside); };
    const auto seats = passengers(*hull);
    if (std::ranges::find(seats, c.player) == seats.end()) return std::unexpected(ErrorCode::not_usable);
    if (c.action == Action::leave)
        return [&ctx, c] { leave(ctx, *ctx.entity(c.target), c.player, true); };
    const bool pig = hull->kind == EntityKind::pig;
    if (hull->kind == EntityKind::happy_ghast) {
        if (ctx.bundle().protocol != 772 || c.action != Action::move || seats[0] != c.player ||
            !adult(*hull) || a.game_mode == 3 || !harness(equipped(*hull, 1).item) ||
            hull->mob().equipped().standing_player) return std::unexpected(ErrorCode::not_usable);
    } else if (rod_mount(hull->kind)) {
        if (!adult(*hull) || a.game_mode == 3 || !steered(ctx, *hull)) return std::unexpected(ErrorCode::not_usable);
        if (c.action == Action::boost) return boost(ctx, c, a.game_mode == 1);
        if (c.action != Action::move) return std::unexpected(ErrorCode::not_usable);
    } else {
        const auto& actor = hull->mob().equipped();
        if (c.action == Action::boost) return std::unexpected(ErrorCode::not_usable);
        if (!accessible(ctx, c.player, c.target, a.game_mode == 1)) return std::unexpected(ErrorCode::not_usable);
        if (c.action == Action::open)
            return [&ctx, c] {
                end_drag(ctx, c.player);
                const auto& e = *ctx.peek_entity(c.target);
                ctx.record(TraceKind::mount_open, block_of(e.position), c.target.value, c.player.hi, c.player.lo);
            };
        if (llama_kind(hull->kind) || actor.riders[0] != c.player || equipped(*hull, 0).empty()) return std::unexpected(ErrorCode::not_usable);
        if (c.action == Action::release)
            return [&ctx, c] {
                auto& state = ctx.entity(c.target)->mob().edit_equipped();
                state.jump = 0;
                state.saddled_jump = false;
            };
        if (std::get<MountData>(actor.profile.data).last_pose < 0) {
            if (c.action != Action::move || (hull->position.x == c.position.x && hull->position.z == c.position.z) ||
                !passable(ctx, physics::box_at(hull->position, 1.7f, 2.375f).deflate(1.e-7)))
                return std::unexpected(ErrorCode::not_usable);
            return [&ctx, c] {
                auto& body = *ctx.entity(c.target);
                auto& h = std::get<MountData>(body.mob().edit_equipped().profile.data);
                h.last_pose = static_cast<std::int64_t>(std::min<Tick>(ctx.now(), INT64_MAX));
                ctx.record(TraceKind::camel_pose, block_of(body.position), c.target.value,
                           static_cast<std::uint64_t>(h.last_pose));
                sound(ctx, body, TraceKind::camel_stand);
                sync(ctx, body);
                stacks::sync(ctx, body.id);
            };
        }
        if (c.action == Action::jump) {
            if (actor.dash || actor.saddled_jump) return std::unexpected(ErrorCode::not_usable);
            return [&ctx, c] {
                auto& e = *ctx.entity(c.target);
                auto& state = e.mob().edit_equipped();
                state.jump = c.data;
                state.saddled_jump = true;
                // The controlling client reports each actual displacement.
                // Applying a second jump impulse here would move riders twice.
                if (e.kind == EntityKind::camel) {
                    state.dash = 55;
                    sound(ctx, e, TraceKind::camel_dash);
                } else {
                    state.rear = 1;
                    if (!e.mob().silent) projectile_sound(ctx, TraceKind::horse_jump, e.id, e.position, 1.f);
                }
            };
        }
    }
    const auto p = hull->position;
    const auto width = pig ? .9f : ground_body(*hull).width;
    const auto height = pig ? .9f : ground_body(*hull).height;
    const auto d = Vec3{c.position.x - p.x, c.position.y - p.y, c.position.z - p.z};
    if (c.position.y < -4095 || c.position.y + height > 4096 || d.x*d.x + d.y*d.y + d.z*d.z > 100.) return std::unexpected(ErrorCode::out_of_reach);
    const auto steps = std::max(1, static_cast<int>(std::ceil(std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)}) * 4.)));
    for (int i = 1; i <= steps; ++i) {
        const auto t = static_cast<double>(i) / steps;
        const Vec3 feet{p.x + t*d.x, p.y + t*d.y, p.z + t*d.z};
        const auto box = physics::box_at(feet, width, height).deflate(1.e-7);
        if (!passable(ctx, box)) return std::unexpected(ErrorCode::not_usable);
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
        auto& body = *ctx.entity(c.target);
        if (body.kind == EntityKind::pig) {
            auto& animal = body.animal();
            auto pose = body.animal_traits();
            pose.yaw = std::fmod(c.yaw, 360.f);
            pose.pitch = c.pitch;
            if (animal.activity.walking()) {
                animal.activity.yaw = pose.steering_yaw();
                animal.activity.waypoint_code = 0;
                animal.food_follow = {};
            }
            // Steering yaw is authoritative for walking animals without
            // a separate orientation record.
            if (animal.activity.walking() && !pose.mobile) pose.yaw = pose.pitch = 0;
            if (animal.fixed_profile() && animal.no_gravity) pose.held_motion = false;
            if (body.valid_animal_traits(pose)) (void)body.set_animal_traits(pose);
        } else {
            auto& m = body.hostile_mob();
            m.yaw = m.head_yaw = c.yaw;
            m.pitch = c.pitch;
        }
        const auto drop = std::max(0., p.y - c.position.y);
        if (drop && (!c.data || ctx.bundle().rules->falls == FallDistance::with_landing)) {
            body.fall_distance = longer_fall(body.fall_distance, static_cast<float>(drop));
            if (ctx.bundle().protocol == 769) body.fall_distance = static_cast<float>(body.fall_distance);
        }
        if (p.y < c.position.y || body.kind == EntityKind::happy_ghast ||
            (body.kind == EntityKind::pig && body.animal().no_gravity)) body.fall_distance = 0;
        body.on_ground = c.data;
        body.velocity = {};
        if (equine(body.kind) || rod_mount(body.kind) || body.kind == EntityKind::happy_ghast) {
            const auto amount = std::lround(100. * std::hypot(c.position.x - p.x, c.position.y - p.y, c.position.z - p.z));
            if (amount > 0) statistics::award(ctx, ctx.player(c.player), body.kind == EntityKind::pig ? "minecraft:pig_one_cm" :
                                              body.kind == EntityKind::strider ? "minecraft:strider_one_cm" :
                                              body.kind == EntityKind::happy_ghast ? "minecraft:happy_ghast_one_cm" : "minecraft:horse_one_cm",
                                              static_cast<std::int32_t>(amount));
        }
        sync(ctx, body);
        stacks::sync(ctx, body.id);
    };
}
} // namespace circuit::gameplay::detail::mounts
