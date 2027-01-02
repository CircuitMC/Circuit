// SPDX-License-Identifier: AGPL-3.0-only
#include "rider_stack.hpp"
#include "boat.hpp"
#include "internal.hpp"
#include "entity_travel.hpp"
#include "mount.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail::stacks {
using namespace contracts;
namespace {
constexpr std::size_t max_stack = 4096; // a whole stack, however wide

bool young(const Entity& e) {
    if (animal_species(e.kind)) return e.animal().timers.age < 0;
    if (e.zombie_family()) return e.zombie().baby;
    if (e.kind == EntityKind::villager) return e.resident().age < 0;
    if (e.kind == EntityKind::cat) return e.mob().cat().profile.age < 0;
    return equipped_kind(e.kind) && young_equipped(e);
}

int phantom_size(const Entity& e) {
    const auto* data = std::get_if<PhantomData>(&e.mob().equipped().profile.data);
    return data ? data->size : 0;
}

float phantom_scale(const Entity& e) { return 1.f + .15f * static_cast<float>(phantom_size(e)); }

// The young whose height is not half of the grown one.
std::optional<double> young_height(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case armadillo: return .65f * double(.6f);
    case camel: return .9000000357627869;
    case dolphin: return .6f * double(.65f);
    case donkey: return .671875;
    case frog: return .375;
    case happy_ghast: return 4. * .2375f;
    case horse: return .862500011920929;
    case husk: case zombie_villager: return 1.006250023841858;
    case llama: case trader_llama: return .5287500023841858;
    case mule: return .721875011920929;
    case panda: return .40625;
    case skeleton_horse: case zombie_horse: return .784375011920929;
    case turtle: return .120000006556511;
    default: return {};
    }
}

std::optional<double> grown_height(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case minecart: return .1875;
    case silverfish: case endermite: return .2375f;
    case snowball: case egg: case ender_pearl: case splash: case experience_bottle: case llama_spit: return .25;
    case small_fireball: case wind_charge: case breeze_wind_charge: case wither_skull: case shulker_bullet: return .3125;
    case cod: case tadpole: return .3f;
    case pufferfish: return .35f;
    case frog: return .375;
    case salmon: case tropical_fish: return .4f;
    case axolotl: return .42f;
    case parrot: return .4625000059604645;
    case arrow: case trident: case cave_spider: case rabbit: return .5;
    case cat: return .512499988079071;
    case turtle: return .55625;
    case allay: case bee: case dolphin: return .6f;
    case ocelot: return .637499988079071;
    case fox: return .6375;
    case armadillo: return .65f;
    case chicken: return .7;
    case vex: return .737500011920929;
    case spider: return .7649999856948853;
    case squid: case glow_squid: return .8f;
    case wolf: return .81875;
    case pig: return .9f - .03125;
    case bat: return .9f;
    case guardian: return .9750000238418579;
    case falling_block: case primed_tnt: return .98f;
    case fireball: case dragon_fireball: case shulker: return 1.;
    case donkey: case goat: return 1.1124999523162842;
    case mule: return 1.212499976158142;
    case sheep: return 1.2374999523162842;
    case panda: return 1.25;
    case skeleton_horse: case zombie_horse: return 1.318750023841858;
    case cow: case mooshroom: return 1.4f - .03125;
    case llama: case trader_llama: return 1.37;
    case polar_bear: return 1.4f;
    case horse: return 1.443750023841858;
    case hoglin: case zoglin: return 1.493749976158142;
    case creeper: case strider: return 1.7f;
    case breeze: return 1.77f;
    case blaze: return 1.8f;
    case snow_golem: return 1.9f;
    case villager: case wandering_trader: return 1.95f;
    case armor_stand: return 1.975f;
    case skeleton: case stray: case bogged: return 1.99f;
    case camel: case evoker: case illusioner: case pillager: case vindicator: case end_crystal: case zombified_piglin: return 2.;
    case zombie: case drowned: case piglin: case piglin_brute: return 2.012500047683716;
    case husk: return 2.075000047683716;
    case sniffer: return 2.09375;
    case zombie_villager: return 2.125;
    case ravager: return 2.2625;
    case witch: return 2.262500047683716;
    case elder_guardian: return 2.3506250381469727;
    case wither_skeleton: return 2.4f;
    case iron_golem: return 2.7f;
    case enderman: return 2.8062500953674316;
    case warden: return 3.1500000953674316;
    case happy_ghast: return 4.;
    case ghast: return 4.0625;
    case giant: return 12.;
    default: return {};
    }
}

// What a rider's own shape adds to the height of its carrier.
double own_height(const Entity& rider, const Entity& carrier) {
    using enum EntityKind;
    switch (rider.kind) {
    case skeleton: case stray: case bogged: case zombie: case zombie_villager: case husk: case drowned:
    case piglin: case piglin_brute: case zombified_piglin: return young(rider) ? -.7f * .5 : -.7f;
    case wither_skeleton: return -.875;
    case pillager: case vindicator: case evoker: case illusioner: return -.6f;
    case allay: case vex: return .04f;
    case spider: return -.3125;
    case phantom: return -.125 * phantom_scale(rider);
    case giant: return -3.75;
    case ghast: return .5;
    case happy_ghast: return young(rider) ? .5 * .2375f : .5;
    case villager: case wandering_trader: return carrier.kind == minecart ? -.1875 : 0.;
    default: return 0.;
    }
}

// `shape` is the rider's box with its feet at the origin, null for a player. Most kinds let their
// riders down on top of themselves.
Vec3 exit_feet(RuleContext& ctx, const Entity& carrier, Vec3 from, const physics::Aabb* shape, float yaw, Exit exit) {
    if (exit == Exit::carrier_gone) return {from.x, std::max(from.y, carrier.position.y), from.z};
    if (carrier.is_vehicle()) return boats::exit_place(ctx, carrier, shape ? *shape : player::body({}), yaw);
    if (mounts::rideable(carrier.kind)) return mounts::exit_place(ctx, carrier, shape);
    return {carrier.position.x, entity_box(carrier).max_y, carrier.position.z};
}

// A player sits before the creatures, behind the players.
void add(Entity& carrier, BoatSeat seat) {
    auto& seats = carrier.aboard.edit().seats;
    const bool first = seat.player != PlayerKey{} && !seats.empty() && seats.front().creature.value &&
                       travel::seated_players(carrier).empty();
    seats.insert(first ? seats.begin() : seats.end(), seat);
}

bool room(const Entity& carrier) { return carries(carrier) && !carrier.returns && carrier.aboard.read().seats.size() < RiderList::most; }

void drop(Entity& carrier, auto matches) { std::erase_if(carrier.aboard.edit().seats, matches); }
} // namespace

std::vector<const Entity*> walk(const Entity& root, const Find& find) {
    std::vector<const Entity*> out;
    const auto visit = [&](auto& self, const Entity& body, std::size_t level) -> bool {
        if (level > RiderList::deepest || out.size() == max_stack) return false;
        out.push_back(&body);
        for (const auto id : travel::riders(body)) {
            const auto* rider = find(id);
            if (!rider || !self(self, *rider, level + 1)) return false;
        }
        return true;
    };
    if (!visit(visit, root, 0)) out.clear();
    return out;
}

Passenger only_player(std::span<const Entity* const> stack) {
    Passenger out;
    for (const auto* body : stack) for (const auto key : travel::seated_players(*body)) {
        if (out.carrier) return {};
        out = {key, body};
    }
    return out;
}

std::vector<const Entity*> whole(const Entity& rider, std::span<const Entity> all) {
    const Find find = [&](EntityId id) -> const Entity* {
        const auto it = std::ranges::lower_bound(all, id, {}, &Entity::id);
        return it == all.end() || it->id != id ? nullptr : &*it;
    };
    std::map<EntityId, const Entity*> carriers;
    for (const auto& body : all) for (const auto id : travel::riders(body)) carriers.emplace(id, &body);
    const auto* root = &rider;
    for (std::size_t steps = 0; steps <= RiderList::deepest; ++steps) {
        const auto it = carriers.find(root->id);
        if (it == carriers.end()) return walk(*root, find);
        root = it->second;
    }
    return {};
}

bool carries(const Entity& carrier) {
    return carrier.kind != EntityKind::marker && carrier.kind != EntityKind::creaking;
}

double carrying_height(const Entity& e) {
    if (e.kind == EntityKind::boat) return e.boat().raft() ? .5 : .1875;
    if (e.slime_family()) return (.52f - .015625) * std::max<unsigned>(e.mob().slime.size, 1);
    if (e.kind == EntityKind::phantom) return .3375f * static_cast<double>(phantom_scale(e));
    if (e.kind == EntityKind::armor_stand) {
        const auto& stand = std::get<StandData>(e.mob().equipped().profile.data);
        if (stand.marker) return 0.;
        return stand.small ? 1.975f * .5 : 1.975f;
    }
    if (e.kind == EntityKind::interaction) {
        // One of the usual size carries at its foot (vehicles/kept).
        const auto& area = e.exhibit().object;
        return area.width == 1.f && area.height == 1.f ? 0. : area.height;
    }
    const bool child = young(e);
    if (e.kind == EntityKind::camel && std::get<MountData>(e.mob().equipped().profile.data).last_pose < 0)
        return (.17000010013580322 + .6) * (child ? .45f : 1.f);
    if (child) if (const auto height = young_height(e.kind)) return *height;
    if (const auto height = grown_height(e.kind)) return child ? *height * .5 : *height;
    const auto box = entity_box(e);
    return box.max_y - box.min_y;
}

Vec3 seat(const Entity& carrier, const Entity& rider) {
    auto feet = carrier.position;
    feet.y += carrying_height(carrier) + own_height(rider, carrier);
    return feet;
}

Vec3 player_seat(const Entity& carrier) {
    auto feet = carrier.position;
    feet.y += carrying_height(carrier) - .6;
    return feet;
}

bool beneath(RuleContext& ctx, EntityId low, EntityId id) {
    for (; id.value; id = ctx.vehicle_of(id)) if (id == low) return true;
    return false;
}

Plan mount(RuleContext& ctx, EntityId id, EntityId rider) {
    const auto* hull = ctx.peek_entity(id);
    const auto* body = ctx.peek_entity(rider);
    if (!hull || !body || id == rider || !room(*hull) || body->returns || ctx.vehicle_of(rider).value)
        return std::unexpected(ErrorCode::not_usable);
    std::size_t level = 1;
    for (auto at = id; at.value; at = ctx.vehicle_of(at)) ++level;
    if (beneath(ctx, rider, id)) return std::unexpected(ErrorCode::not_usable);
    const auto height = [&](auto& self, EntityId of) -> std::size_t {
        std::size_t most{};
        if (const auto* e = ctx.peek_entity(of)) for (const auto next : travel::riders(*e)) most = std::max(most, 1 + self(self, next));
        return most;
    };
    if (level - 1 + height(height, rider) > RiderList::deepest) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, id, rider] {
        add(*ctx.entity(id), {.creature = rider});
        ctx.bind_vehicle(rider, id);
        boats::follow(ctx, rider);
    };
}

Plan mount(RuleContext& ctx, EntityId id, PlayerKey key) {
    const auto* hull = ctx.peek_entity(id);
    if (!hull || !room(*hull) || player_seat(*hull).y < -4096 || player_seat(*hull).y > 4096)
        return std::unexpected(ErrorCode::not_usable);
    return [&ctx, id, key] {
        auto& actor = *ctx.player(key).avatar;
        actor.clear_motion();
        actor.vehicle = id;
        actor.on_ground = false;
        actor.fall_distance = 0;
        add(*ctx.entity(id), {.player = key});
        sync(ctx, id);
    };
}

void release(RuleContext& ctx, EntityId id, EntityId rider, Exit exit) {
    auto* hull = ctx.entity(id);
    if (!hull || !aboard(*hull, rider)) return;
    drop(*hull, [&](const BoatSeat& seat) { return seat.creature == rider; });
    ctx.bind_vehicle(rider, {});
    const auto* body = ctx.peek_entity(rider);
    if (exit == Exit::stay || !body) return;
    const auto from = body->position;
    const auto shape = entity_box(*body).move(-from.x, -from.y, -from.z);
    const auto feet = exit_feet(ctx, *ctx.peek_entity(id), from, &shape, travel::yaw(*body), exit);
    if (feet == from || !entity_level(ctx, feet.y) || !within_border(feet)) return;
    const auto src = chunk_of(block_of(from)), dst = chunk_of(block_of(feet));
    if (src != dst) ctx.record(TraceKind::entity_changed_chunk, block_of(feet), rider.value, pack_chunk(src), pack_chunk(dst));
    ctx.relocate_entity(rider, feet);
    boats::moved(ctx, rider);
}

void release(RuleContext& ctx, EntityId id, PlayerKey key, Exit exit) {
    auto* hull = ctx.entity(id);
    if (!hull || !aboard(*hull, key)) return;
    drop(*hull, [&](const BoatSeat& seat) { return seat.player == key; });
    const auto* prior = ctx.peek_player(key);
    if (!prior || !prior->avatar || prior->avatar->vehicle != id) return;
    auto& owner = *ctx.player(key).avatar;
    owner.vehicle = {};
    if (exit == Exit::stay || owner.living.dead || owner.dimension != ctx.dimension()) return;
    owner.position = exit_feet(ctx, *ctx.peek_entity(id), owner.position, nullptr, owner.yaw, exit);
    owner.on_ground = false;
    owner.fall_distance = 0;
    ctx.relocate_player(key, owner.position);
}

void release_all(RuleContext& ctx, EntityId id, Exit exit) {
    while (const auto* hull = ctx.peek_entity(id)) {
        if (hull->aboard.read().seats.empty()) return;
        const auto last = hull->aboard.read().seats.back();
        if (last.creature.value) release(ctx, id, last.creature, exit);
        else release(ctx, id, last.player, exit);
    }
}

void sync(RuleContext& ctx, EntityId id) {
    const auto* hull = ctx.peek_entity(id);
    if (!hull) return;
    const auto seats = hull->aboard.read().seats;
    for (const auto& seat : seats) {
        if (seat.creature.value) {
            if (ctx.peek_entity(seat.creature)) boats::follow(ctx, seat.creature);
            continue;
        }
        const auto* inv = ctx.peek_player(seat.player);
        const auto feet = player_seat(*ctx.peek_entity(id));
        if (!inv || !inv->avatar || inv->avatar->vehicle != id || inv->avatar->living.dead || feet.y < -4096 || feet.y > 4096 ||
            inv->avatar->dimension != ctx.dimension() || !ctx.presence_of(seat.player)) {
            release(ctx, id, seat.player, Exit::stay);
            continue;
        }
        if (inv->avatar->position == feet) continue;
        ctx.player(seat.player).avatar->position = feet;
        ctx.relocate_player(seat.player, feet);
    }
}
} // namespace circuit::gameplay::detail::stacks
