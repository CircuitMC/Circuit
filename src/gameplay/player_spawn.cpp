// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_environment.hpp"
#include "boat.hpp"
#include "door_keeping.hpp"
#include "player_spawn.hpp"
#include "sensor.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/sign.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail {
using namespace contracts;

namespace {
std::string_view spawn_block_name(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto id = registry::block_of(s.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

struct Bed {
    Direction facing{Direction::north};
    bool head{}, occupied{};
};

std::optional<Bed> bed(BlockState s) {
    if (!spawn_block_name(s).ends_with("_bed")) return {};
    Bed result;
    for (const auto& [name, value] : registry::properties(s.registry_state())) {
        if (name == "part") result.head = value == "head";
        if (name == "occupied") result.occupied = value == "true";
        if (name == "facing") {
            if (value == "south") result.facing = Direction::south;
            if (value == "west") result.facing = Direction::west;
            if (value == "east") result.facing = Direction::east;
        }
    }
    return result;
}

int charges(BlockState s) {
    if (spawn_block_name(s) != "respawn_anchor") return -1;
    for (const auto& [k, v] : registry::properties(s.registry_state()))
        if (k == "charges" && v.size() == 1) return v.front() - '0';
    return -1;
}

// Query the fluid layout before removing the anchor and updating
// neighbors. A source can always fill the vacant cell. Side flows
// need at least two units and must not already flow down into water.
bool flooded_anchor(RuleContext& ctx, BlockPos pos) {
    const auto water = [&](BlockPos at) {
        return in_world(ctx.world(), at) && holds_water_fluid(ctx.block(at));
    };
    if (water(pos.relative(Direction::up))) return true;
    for (const auto d : contracts::horizontal_directions) {
        const auto side = pos.relative(d);
        if (!in_world(ctx.world(), side)) continue;
        const auto state = ctx.block(side);
        if (!holds_water_fluid(state)) continue;
        if (!state.is(BlockType::water) || (!state.flag() && !state.level())) return true;
        if ((state.flag() || state.level() < 7) && !water(side.relative(Direction::down))) return true;
    }
    return false;
}

BlockState with_charge(BlockState s, int n) {
    const std::array<registry::Property, 1> values{{{"charges", std::to_string(n)}}};
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), values).value());
}

void signal(RuleContext& ctx, PlayerKey key, BlockPos pos, std::uint64_t flags) {
    if (flags) ctx.record(TraceKind::player_spawn_block, pos, key.hi, key.lo, flags);
}

void bind_point(RuleContext& ctx, PlayerKey key, BlockPos pos, float yaw, std::uint64_t flags) {
    auto& old = ctx.player(key).avatar->respawn;
    // Changing the angle alone does not produce a new spawn notice.
    if (!old || old->dimension != ctx.dimension() || old->position != pos) flags |= spawn_feedback::changed;
    old = RespawnPoint{ctx.dimension(), pos, yaw, false};
    signal(ctx, key, pos, flags);
}

// The displayed threshold and the count of players asleep for at least
// 100 ticks are independent. Only the latter can advance the day.
struct SleepCount {
    std::uint64_t eligible{}, asleep{}, ready{};
    void add(RuleContext& ctx, const Presence& p) {
        if (p.spectator) return;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead) return;
        ++eligible;
        if (!inv->avatar->sleeping_at) return;
        ++asleep;
        if (inv->avatar->sleep_timer >= 100) ++ready;
    }
    std::uint64_t needed(int percent) const {
        if (percent > 100) return eligible + 1;
        return std::max<std::uint64_t>(1, (eligible * std::max(percent, 0) + 99) / 100);
    }
};

void report_sleep(RuleContext& ctx, PlayerKey key, BlockPos head, bool entering, bool announce) {
    std::uint64_t event = entering ? sleep_event::entered : 0;
    const int percent = ctx.game_rule("playersSleepingPercentage");
    if (announce && percent <= 100) {
        SleepCount count;
        for (const auto& p : ctx.presences()) count.add(ctx, p);
        const auto needed = count.needed(percent);
        if (needed <= sleep_event::count_mask && count.asleep <= sleep_event::count_mask)
            event |= count.asleep | (needed << 32);
    }
    ctx.record(TraceKind::player_sleep, head, key.hi, key.lo, event);
}

void occupied(RuleContext& ctx, BlockPos pos, bool value) {
    const auto s = ctx.block(pos);
    const auto part = bed(s);
    if (!part || part->occupied == value) return;
    auto properties = registry::properties(s.registry_state());
    for (auto& [name, field] : properties)
        if (name == "occupied") field = value ? "true" : "false";
    const auto next = registry::state_of(*registry::block_of(s.registry_state()), properties).value();
    set_block(ctx, pos, BlockState::registered(next));
}

void begin_sleep(RuleContext& ctx, PlayerKey key, BlockPos head, BlockPos foot) {
    auto& inv = ctx.player(key);
    statistics::award(ctx, inv, "minecraft:sleep_in_bed");
    statistics::reset(ctx, inv, "minecraft:time_since_rest");
    auto& a = inv.avatar.value();
    // Whoever lies down leaves the vehicle. On 1.21.8 they sleep where they
    // got off, on 1.21.4 in the bed (creatures/bed_from_vehicle).
    const bool beside = a.vehicle.value && ctx.bundle().protocol == 772;
    if (a.vehicle.value) boats::detach(ctx, key, beside);
    a.sleeping_at = head;
    a.sleep_timer = 0;
    a.clear_motion();
    if (!beside) a.position = {head.x + .5, head.y + .6875, head.z + .5};
    a.fall_distance = 0;
    a.on_ground = a.sprinting = false;
    a.portal.charge = 0;
    a.portal.nether_entry.reset();
    a.portal.end_entry = false;
    occupied(ctx, head, true);
    occupied(ctx, foot, true);
    report_sleep(ctx, key, head, true, true);
}

// Which creatures keep a player out of bed (both official servers, travel/neighbors).
// Slimes, ghasts, hoglins, phantoms and shulkers do not, and a zombified
// piglin does only while it is angry with that player.
bool keeps_awake(const Entity& e, PlayerKey key) {
    using enum EntityKind;
    switch (e.kind) {
    case zombified_piglin: return e.piglin().angry_at == key;
    case blaze: case bogged: case breeze: case cave_spider: case creaking: case creeper: case drowned:
    case elder_guardian: case enderman: case endermite: case evoker: case giant: case guardian: case husk:
    case illusioner: case piglin: case piglin_brute: case pillager: case ravager: case silverfish:
    case skeleton: case spider: case stray: case vex: case vindicator: case warden: case witch: case wither:
    case wither_skeleton: case zoglin: case zombie: case zombie_villager: return true;
    default: return false;
    }
}

// Their bodies count within eight blocks to the sides of the pillow's middle
// and five above and below its floor, through walls and while they die.
bool guarded(RuleContext& ctx, PlayerKey key, BlockPos head) {
    const double x = head.x + .5, y = head.y, z = head.z + .5;
    for (const auto id : entities_intersecting(ctx, {x - 8, y - 5, z - 8, x + 8, y + 5, z + 8}))
        if (const auto* e = ctx.peek_entity(id); e && keeps_awake(*e, key)) return true;
    return false;
}

bool near_bed(Vec3 at, BlockPos p) {
    return std::abs(at.x - (p.x + 0.5)) <= 3 && std::abs(at.y - (p.y + 0.5)) <= 2 &&
           std::abs(at.z - (p.z + 0.5)) <= 3;
}
} // namespace

std::optional<BlockState> charged_anchor(BlockState state) {
    const int fuel = charges(state);
    if (fuel < 0 || fuel >= 4) return {};
    return with_charge(state, fuel + 1);
}

std::optional<SpawnPlan> plan_spawn_block(RuleContext& ctx, const PlayerUse& c, const PlayerInventory& inventory,
                                          BlockState clicked) {
    const auto part = bed(clicked);
    const int fuel = charges(clicked);
    if (!part && fuel < 0) return {};
    const auto& a = *inventory.avatar;
    if (a.sleeping_at) return SpawnPlan{std::unexpected(ErrorCode::not_usable)};
    const bool main = c.slot != offhand_slot;
    const auto& held = inventory.slots[c.slot];
    const auto& other = inventory.slots[main ? offhand_slot : hotbar_first + a.held];
    if (c.sneaking && (!held.empty() || !other.empty())) return {};
    if (!(c.reach & 1)) return SpawnPlan{std::unexpected(ErrorCode::out_of_reach)};
    const auto key = c.player;
    if (part) {
        if (!main) return {};
        const auto head = part->head ? c.pos : c.pos.relative(part->facing);
        const auto foot = head.relative(opposite(part->facing));
        const auto pillow = bed(ctx.block(head));
        const auto base = bed(ctx.block(foot));
        if (!pillow || !base || !pillow->head || base->head || pillow->facing != base->facing)
            return SpawnPlan{std::unexpected(ErrorCode::not_usable)};
        if (ctx.dimension() != DimensionId::overworld)
            return SpawnPlan{[&ctx, head, foot] {
                set_block(ctx, foot, blocks::air());
                set_block(ctx, head, blocks::air());
                explode_respawn_block(ctx, head);
            }};
        std::uint64_t warning{};
        if (pillow->occupied) {
            for (const auto id : ctx.entities_in_cell(head)) {
                const auto* actor = ctx.peek_entity(id);
                if (actor && actor->kind == EntityKind::villager && actor->resident().sleeping &&
                    actor->resident().home && actor->resident().home->position == head)
                    return SpawnPlan{[&ctx, id] { villager_bed(ctx, id, false); }};
            }
            warning = spawn_feedback::occupied;
        }
        else if (!near_bed(a.position, head) && !near_bed(a.position, foot)) warning = spawn_feedback::too_far;
        else {
            for (const auto p : {foot, head}) {
                const auto above = ctx.block(p.relative(Direction::up));
                if (animal::suffocating(above)) warning = spawn_feedback::obstructed;
            }
        }
        if (warning) return SpawnPlan{[&ctx, key, head, warning] { signal(ctx, key, head, warning); }};
        auto yaw = std::fmod(a.yaw, 360.f);
        if (yaw >= 180) yaw -= 360;
        if (yaw < -180) yaw += 360;
        // The point is bound even if the player does not get to sleep.
        const auto flags = ctx.sky().darken < 4 ? spawn_feedback::daylight :
            a.game_mode != 1 && guarded(ctx, key, head) ? spawn_feedback::unsafe : 0;
        return SpawnPlan{[&ctx, key, head, foot, yaw, flags] {
            bind_point(ctx, key, head, yaw == 0 ? 0 : yaw, flags);
            if (!flags) begin_sleep(ctx, key, head, foot);
        }};
    }
    if (main && held.item != items::glowstone && other.item == items::glowstone) return {};
    if (held.item == items::glowstone && fuel < 4) {
        const auto changed = with_charge(clicked, fuel + 1);
        return SpawnPlan{[&ctx, c, changed] {
            play_block_sound(ctx, c.pos, contracts::SoundEvent::anchor_charge, changed);
            vibration::block(ctx, vibration::Event::block_change, c.pos, c.player);
            set_block(ctx, c.pos, changed);
            if (c.survival) {
                auto& inv = ctx.player(c.player);
                auto& stack = inv.slots[c.slot];
                if (!--stack.count) stack = {};
                record_slot(ctx, inv, c.slot);
            }
        }};
    }
    if (!main || !fuel) return {};
    const auto pos = c.pos;
    if (ctx.dimension() != DimensionId::the_nether)
        return SpawnPlan{[&ctx, pos] {
            const bool flooded = flooded_anchor(ctx, pos);
            set_block(ctx, pos, blocks::air());
            explode_respawn_block(ctx, pos, flooded);
        }};
    return SpawnPlan{[&ctx, key, pos] { bind_point(ctx, key, pos, 0, 0); }};
}

namespace {
// Both observed releases return these binary32 headings when the
// surrounding cells are obstructed one by one. Preserve the tiny offset
// from north and the different rounding on the diagonals.
float facing_origin(int dx, int dz) {
    if (dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1) {
        constexpr float heading[3][3]{
            {-45.0000114440918f, -4.9415598368796054e-6f, 45.000003814697266f},
            {-90.f, -90.f, 89.99999237060547f},
            {-134.99998474121094f, -180.f, 135.f}
        };
        return heading[dz + 1][dx + 1];
    }
    const auto angle = std::atan2(double(-dz), double(-dx)) * 57.2957763671875 - 90.;
    return static_cast<float>(angle < -180 ? angle + 360 : angle);
}

// Nobody is put into these or onto them (both official servers, probe
// travel/bedside). Blocks around the head are not asked. An End portal keeps
// them out only on 1.21.4; on 1.21.8 it takes them on.
bool unwelcome(BlockState s, std::int32_t protocol) {
    if (is_lava(s)) return true;
    const auto state = physics::registry_state_of(s);
    const auto id = state ? registry::block_of(*state) : std::nullopt;
    if (!id) return false;
    const auto name = registry::game_name(*id);
    if (name == "campfire" || name == "soul_campfire") return registry::property_value(*state, "lit") == "true";
    return name == "fire" || name == "soul_fire" || name == "sweet_berry_bush" || name == "wither_rose" || name == "powder_snow" ||
           name == "magma_block" || name == "cactus" || (name == "end_portal" && protocol == 769);
}

// A ladder and an open trapdoor carry nobody, whatever height they have.
bool carries_nobody(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto id = state ? registry::block_of(*state) : std::nullopt;
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "ladder" || (name.ends_with("trapdoor") && registry::property_value(*state, "open") == "true");
}

// Evaluate the player's actual footprint in the target column. A slab
// or a bed may supply the floor within the selected block.
struct SpawnSearch {
    RuleContext& ctx;
    BlockPos origin;
    bool missing{};

    std::optional<SpawnLanding> stand(BlockPos pos) {
        if (missing || !within_border(pos) || !ctx.world().contains_y(pos.y)) return {};
        const auto release = ctx.bundle().schema.content_release;
        const auto protocol = ctx.bundle().protocol;
        const auto read = [&](int dy) {
            const BlockPos p{pos.x, pos.y + dy, pos.z};
            if (!ctx.world().contains_y(p.y)) return blocks::air();
            const auto cell = ctx.block(p);
            missing |= cell.is_unloaded();
            return cell;
        };
        const auto covers = [](const registry::Box& b) {
            return b.max_x > .2 && b.min_x < .8 && b.max_z > .2 && b.min_z < .8;
        };
        const auto here = read(0);
        if (missing || unwelcome(here, protocol)) return {};
        double height = -1.;
        if (!carries_nobody(here))
            for (auto b : physics::collision_boxes(here, release)) height = std::max(height, b.max_y);
        if (height >= 1.) return {};
        if (height < 0.) {
            const auto base = read(-1);
            if (missing || unwelcome(base, protocol) || carries_nobody(base)) return {};
            for (auto b : physics::collision_boxes(base, release)) height = std::max(height, b.max_y - 1.);
            if (height < 0. || height >= 1.) return {}; // full ground, or a fence
        }
        for (int i = 1; i < height + 1.8; ++i) {
            const auto above = read(i);
            if (missing) return {};
            for (auto b : physics::collision_boxes(above, release))
                if (covers(b) && i + b.min_y < height + 1.8) return {};
        }
        const int dx = pos.x - origin.x, dz = pos.z - origin.z;
        return SpawnLanding{{pos.x + .5, pos.y + height, pos.z + .5}, facing_origin(dx, dz)};
    }

    std::optional<SpawnLanding> anchor() {
        constexpr std::array<std::array<int, 2>, 8> ring{{
            {0, -1}, {-1, 0}, {0, 1}, {1, 0}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}
        }};
        for (int dy : {0, -1, 1})
            for (auto [dx, dz] : ring)
                if (auto spot = stand({origin.x + dx, origin.y + dy, origin.z + dz})) return spot;
        return stand(origin.relative(Direction::up));
    }

    std::optional<SpawnLanding> bedside(Direction facing, float yaw) {
        const auto foot = origin.relative(opposite(facing));
        const auto side = facing == Direction::south || facing == Direction::north
            ? (yaw < 0 ? Direction::west : Direction::east)
            : (std::abs(yaw) > 90 ? Direction::south : Direction::north);
        const auto behind = foot.relative(opposite(facing));
        const auto ahead = origin.relative(facing);
        const auto far = opposite(side);
        for (const auto pos : {origin.relative(side), foot.relative(side), behind.relative(side), behind,
                               behind.relative(far), foot.relative(far), origin.relative(far), ahead.relative(far),
                               ahead, ahead.relative(side), origin, foot})
            if (auto spot = stand(pos)) return spot;
        return {};
    }
};
} // namespace

bool finish_night(RuleContext& ctx, const std::map<PlayerKey, Presence>& players, Weather& weather,
                  std::int64_t& day_time) {
    SleepCount count;
    for (const auto& [_, p] : players) count.add(ctx, p);
    if (!count.ready || count.ready < count.needed(ctx.game_rule("playersSleepingPercentage"))) return false;
    if (ctx.game_rule("doDaylightCycle")) {
        const auto delta = 24000 - day_time % 24000;
        if (day_time >= INT64_MAX - delta) throw std::overflow_error("sleep: day time exhausted");
        day_time += delta;
    }
    if (ctx.game_rule("doWeatherCycle") && weather.rain_visible()) {
        weather.raining = weather.thundering = false;
        weather.rain_time = weather.thunder_time = 0;
    }
    return true;
}

// Villagers use the same two occupied bits as players. A wake-up can
// relocate the actor across a column boundary. Do not keep a reference
// to the old actor beyond the relocation.
bool villager_bed(RuleContext& ctx, EntityId id, bool entering) {
    auto* actor = ctx.entity(id);
    if (!actor || actor->kind != EntityKind::villager) return false;
    auto& v = actor->edit_resident();
    if (entering == v.sleeping || !v.home || v.home->dimension != ctx.dimension()) return false;
    const auto head = v.home->position;
    const auto pillow = bed(ctx.block(head));
    const auto now = static_cast<std::int64_t>(ctx.now());
    Vec3 destination = actor->position;
    if (pillow && pillow->head) {
        const auto foot = head.relative(opposite(pillow->facing));
        const auto other = bed(ctx.block(foot));
        const bool whole = other && !other->head && other->facing == pillow->facing;
        if (entering && (!whole || pillow->occupied || other->occupied ||
                         !ctx.chunk_generation(chunk_of(head)) || ctx.vehicle_of(id).value)) return false;
        if (entering) {
            door_keeping::rest(ctx, *actor);
            destination = {head.x + .5, head.y + .5625, head.z + .5};
            actor->velocity = {};
            v.last_slept = now;
        } else if (actor->mob().health > 0.f) {
            SpawnSearch search{ctx, head};
            const auto spot = search.bedside(pillow->facing, std::remainder(actor->mob().yaw, 360.f));
            destination = spot ? spot->position : Vec3{head.x + .5, head.y + 1.1, head.z + .5};
            if (spot) actor->mob().yaw = actor->mob().head_yaw = spot->yaw;
        }
        occupied(ctx, head, entering);
        if (whole) occupied(ctx, foot, entering);
    } else if (entering) return false;
    if (!entering) v.last_woken = now;
    v.sleeping = entering;
    actor->mob().pitch = 0;
    if (actor->position != destination && within_border(destination) &&
        ctx.chunk_generation(chunk_of(block_of(destination)))) ctx.relocate_entity(id, destination);
    return true;
}
void leave_bed(RuleContext& ctx, PlayerKey key, PlayerAvatar& a, WakeReason reason) {
    if (!a.sleeping_at) return;
    const auto head = *a.sleeping_at;
    const auto pillow = bed(ctx.block(head));
    if (pillow && pillow->head) {
        const auto foot = head.relative(opposite(pillow->facing));
        occupied(ctx, head, false);
        if (const auto other = bed(ctx.block(foot)); other && !other->head && other->facing == pillow->facing)
            occupied(ctx, foot, false);
        if (reason != WakeReason::death) {
            SpawnSearch search{ctx, head};
            const auto spot = search.bedside(pillow->facing, std::remainder(a.yaw, 360.f));
            a.position = spot ? spot->position : Vec3{head.x + .5, head.y + 1.1, head.z + .5};
            if (spot) a.yaw = spot->yaw;
            a.pitch = 0;
            a.fall_distance = 0;
        }
    }
    a.sleeping_at.reset();
    a.sleep_timer = reason == WakeReason::manual || reason == WakeReason::morning ? 100 : 0;
    report_sleep(ctx, key, head, false, reason != WakeReason::morning);
}

void tick_sleep(RuleContext& ctx, PlayerKey key, PlayerAvatar& a, bool skipped) {
    if (a.sleeping_at) {
        const auto part = bed(ctx.block(*a.sleeping_at));
        if (!part || !part->head || !part->occupied) {
            leave_bed(ctx, key, a, WakeReason::interrupted);
            return;
        }
        if (!skipped && ctx.sky().darken >= 4) {
            if (a.sleep_timer < 100) ++a.sleep_timer;
            return;
        }
        leave_bed(ctx, key, a, WakeReason::morning);
    }
    if (a.sleep_timer && ++a.sleep_timer >= 110) a.sleep_timer = 0;
}

bool sync_bed_position(RuleContext& ctx, const CommandBody& body, std::map<PlayerKey, Presence>& players) {
    const auto* click = contracts::get_if<PlayerUse>(&body);
    if (!click) return false;
    const auto* p = ctx.peek_player(click->player);
    if (!p || !p->avatar || !p->avatar->sleeping_at) return false;
    auto it = players.find(click->player);
    if (it == players.end() || it->second.position == p->avatar->position) return false;
    ctx.relocate_player(click->player, p->avatar->position);
    return true;
}

bool can_load_spawn(const VersionBundle& bundle, const RespawnPoint& point) noexcept {
    const auto center = chunk_of(point.position);
    const auto radius = bundle.limits.max_load_radius + (point.forced ? 0 : 1);
    const int edge = world_border / 16 - radius;
    return point.position.y >= -4096 && point.position.y < 4096 &&
           center.x >= -edge && center.x < edge && center.z >= -edge && center.z < edge;
}

bool spawn_uses_neighbors(DimensionId dimension, BlockState s) {
    return (dimension == DimensionId::the_nether && charges(s) > 0) ||
           (dimension == DimensionId::overworld && bed(s).has_value());
}

// Whether a body may return into the cell at a point that the command chose
// (travel/bedside): a cobweb or an open gate is refused, a fire is not.
static bool leaves_room(BlockState s) {
    const auto type = s.type();
    if (type == BlockType::water || type == BlockType::moving_piston || is_lava(s)) return false;
    const auto state = physics::registry_state_of(s);
    if (state && registry::block_of(*state) == registry::find_block("1.21.8", "moving_piston")) return false;
    return type == BlockType::pressure_plate || type == BlockType::weighted_plate || is_sign(s) || is_banner(s) ||
           !state || (!registry::solid(*state) && registry::block_of(*state) != registry::find_block("1.21.8", "bubble_column"));
}

Result<std::optional<SpawnLanding>> personal_spawn(RuleContext& ctx, const PlayerAvatar& avatar) {
    if (!avatar.respawn) return std::nullopt;
    const auto& point = *avatar.respawn;
    const auto at = point.position;
    if (!can_load_spawn(ctx.bundle(), point)) return std::nullopt;
    if (ctx.world().contains_y(at.y)) {
        const auto s = ctx.block(at);
        if (s.is_unloaded()) return std::unexpected(ErrorCode::unloaded_chunk);
        SpawnSearch search{ctx, at};
        if (const int n = charges(s); n > 0 && point.dimension == DimensionId::the_nether) {
            auto spot = search.anchor();
            if (search.missing) return std::unexpected(ErrorCode::unloaded_chunk);
            if (spot && avatar.living.dead) set_block(ctx, at, with_charge(s, n - 1));
            return spot;
        }
        if (const auto part = bed(s); part && point.dimension == DimensionId::overworld) {
            const auto spot = search.bedside(part->facing, point.angle);
            if (search.missing) return std::unexpected(ErrorCode::unloaded_chunk);
            return spot;
        }
    }
    if (!point.forced) return std::nullopt;
    // The command can select free space without a floor. A build-height
    // boundary is also free space, unlike an unloaded column.
    for (int dy : {0, 1}) {
        const BlockPos pos{at.x, at.y + dy, at.z};
        if (!ctx.world().contains_y(pos.y)) continue;
        const auto cell = ctx.block(pos);
        if (cell.is_unloaded()) return std::unexpected(ErrorCode::unloaded_chunk);
        if (!leaves_room(cell)) return std::nullopt;
    }
    return SpawnLanding{{at.x + 0.5, at.y + 0.1, at.z + 0.5}, point.angle};
}
} // namespace circuit::gameplay::detail
