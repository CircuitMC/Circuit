// SPDX-License-Identifier: AGPL-3.0-only
#include "pale_heart.hpp"
#include "growth.hpp"
#include "creaking.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::hearts {
using namespace contracts;
namespace {
std::string_view name(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto id = registry::block_of(s.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

std::string property(BlockState s, std::string_view key) {
    if (const auto state = physics::registry_state_of(s))
        for (const auto& [k,v] : registry::properties(*state)) if (k == key) return v;
    return {};
}

BlockState with(BlockState s, std::string_view key, std::string_view value) {
    if (!s.is(BlockType::other)) return s;
    auto props = registry::properties(s.registry_state());
    for (auto& [k,v] : props) if (k == key && v != value) {
        v = value;
        const auto type = registry::block_of(s.registry_state());
        if (type) if (const auto id = registry::state_of(*type,props)) return BlockState::registered(*id);
    }
    return s;
}

bool night(RuleContext& ctx) {
    return ctx.dimension() == DimensionId::overworld && ctx.sky().darken >= 4;
}

bool powered(BlockState s) {
    const auto phase = property(s,"creaking_heart_state");
    return phase.empty() ? property(s,"active") == "true" : phase != "uprooted";
}

BlockState refresh(RuleContext& ctx, BlockPos pos, BlockState s, bool linked) {
    const auto axis = property(s,"axis");
    const auto dir = axis == "x" ? Direction::east : axis == "y" ? Direction::up : Direction::south;
    bool supported = true;
    for (const auto side : {dir,opposite(dir)}) {
        const auto p = pos.relative(side);
        if (!ctx.world().contains_y(p.y) || !within_border(p)) {
            supported = false;
            break;
        }
        const auto log = ctx.block(p);
        if (log.is_unloaded()) return s;
        if (name(log) != "pale_oak_log" || property(log,"axis") != axis) supported = false;
    }
    if (linked && !supported) return s;
    return ctx.bundle().protocol == 769 ? with(s,"active",supported ? "true" : "false") :
        with(s,"creaking_heart_state",!supported ? "uprooted" : night(ctx) ? "awake" : "dormant");
}

double squared(Vec3 at, BlockPos p) {
    const auto x = at.x-p.x, y = at.y-p.y, z = at.z-p.z;
    return x*x+y*y+z*z;
}

const CreakingData& tree(const Entity& e) {
    return std::get<CreakingData>(e.mob().equipped().profile.data);
}
CreakingData& tree(Entity& e) {
    return std::get<CreakingData>(e.mob().edit_equipped().profile.data);
}

bool matches(const Entity& e, BlockPos p, const Heart& h) {
    return e.kind == EntityKind::creaking && e.uuid == entity::Uuid{h.high,h.low} && tree(e).home == p;
}

void detach(RuleContext& ctx, EntityId id, bool player) {
    auto* e = ctx.entity(id);
    if (!e || e->kind != EntityKind::creaking || !e->mob().health || tree(*e).crumbling) return;
    const auto at = block_of(e->position);
    auto& m = e->mob();
    auto& d = tree(*e);
    if (player || ctx.bundle().protocol == 772) {
        d.crumbling = player ? 45 : 0;
        d.frozen = d.active = false;
        d.recoil = d.trapped = 0;
        m.health = 0;
        m.hurt_time = m.death_time = 0;
        m.activity = {};
        m.victim = {};
        m.edit_equipped().restored_hurt = 0;
        e->velocity = {};
        ctx.record(player ? TraceKind::creaking_crumble : TraceKind::creaking_fell,at,id.value,m.silent);
    } else {
        ctx.record(TraceKind::creaking_fell,at,id.value,m.silent);
        ctx.record(TraceKind::entity_removed,at,id.value,static_cast<std::uint64_t>(RemovalReason::despawned));
        ctx.remove_entity(id);
    }
}

bool near_player(RuleContext& ctx, BlockPos p) {
    for (const auto& eye : ctx.presences())
        if (!eye.spectator && squared(eye.position,p) < 1024.) return true;
    return false;
}

bool clear(RuleContext& ctx, const Entity& e) {
    const auto box = entity_box(e);
    for (const auto& p : ctx.presences())
        if (!p.spectator && player::body(p.position,ctx.player_pose(p.player)).intersects(box)) return false;
    const auto b = block_of(e.position);
    for (const auto id : ctx.entities_in_cells({b.x-3,b.y-12,b.z-3},{b.x+3,b.y+3,b.z+3})) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind == EntityKind::item || other->kind == EntityKind::experience_orb) continue;
        if (other->leash_body() && entity_box(*other).intersects(box)) return false;
    }
    return true;
}

std::optional<Vec3> floor(RuleContext& ctx, BlockPos home) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        BlockPos p{home.x+int(ctx.random_int(33))-16,home.y+8,home.z+int(ctx.random_int(33))-16};
        if (!within_border(p) || !ctx.runs_entities(chunk_of(p))) continue;
        for (; p.y >= home.y-8; --p.y) {
            if (!ctx.world().contains_y(p.y-1) || !ctx.world().contains_y(p.y+2)) continue;
            if (!face_sturdy(ctx, ctx.block(p.relative(Direction::down)),Direction::up)) continue;
            bool open = true;
            for (int y = 0; y < 3; ++y) {
                const auto cell = ctx.block({p.x,p.y+y,p.z});
                if (cell.is_unloaded() || has_collision(cell) || holds_water_fluid(cell) || is_lava(cell) ||
                    is_fire(cell) || is_soul_fire(cell)) open = false;
            }
            if (!open) continue;
            Entity shape{EntityKind::creaking};
            shape.position = {p.x+.5,double(p.y),p.z+.5};
            if (clear(ctx,shape)) return shape.position;
        }
    }
    return {};
}

void call(RuleContext& ctx, BlockPos p, Heart& h) {
    if (!ctx.difficulty() || !ctx.game_rule("doMobSpawning") || !ctx.final_ids() ||
        !ctx.can_spawn_linked(1) || !near_player(ctx,p)) return;
    const auto room = floor(ctx,p);
    if (!room) return;
    Entity e{EntityKind::creaking};
    e.position = *room;
    e.last_tick = ctx.now();
    e.on_ground = true;
    tree(e).home = p;
    keep_random(e,LevelRandom(ctx.random_draws([](auto& r) { return r.next_long(); })));
    const auto id = ctx.spawn_entity(e);
    record_spawn(ctx,id,e);
    const auto born = ctx.peek_entity(id)->uuid;
    h.high = born.high;
    h.low = born.low;
    ctx.record(TraceKind::heart_call,p,id.value);
}

// A hit can coat several faces, including a face of an existing clump.
// Search only through the nearby connected pale oak logs.
std::string_view side(Direction d) {
    using enum Direction;
    switch (d) {
    case down: return "down";
    case up: return "up";
    case north: return "north";
    case south: return "south";
    case east: return "east";
    case west: return "west";
    }
    return {};
}

void coat(RuleContext& ctx, BlockPos origin) {
    const auto type = registry::find_block(ctx.bundle().schema.content_release,"minecraft:resin_clump");
    if (!type) return;
    struct Branch { BlockPos p; unsigned depth; };
    struct Site { BlockPos p; Direction face; };
    std::vector<Branch> logs{{origin,0}};
    std::vector<Site> sites;
    for (std::size_t i = 0; i < logs.size(); ++i) {
        const auto [p,depth] = logs[i];
        for (const auto dir : all_directions) {
            const auto q = p.relative(dir);
            if (!within_border(q) || !ctx.world().contains_y(q.y)) continue;
            const auto cell = ctx.block(q);
            if (cell.is_unloaded()) continue;
            if (name(cell) == "pale_oak_log") {
                if (depth < 2 && logs.size() < 64 && std::ranges::none_of(logs,[&](auto a){return a.p == q;}))
                    logs.push_back({q,depth+1});
            } else if (depth && (cell.is_air() || cell == blocks::water_source() ||
                       (resin(cell) && property(cell,side(opposite(dir))) == "false"))) {
                sites.push_back({q,opposite(dir)});
            }
        }
    }
    const auto count = 2u + ctx.random_int(2);
    for (unsigned i = 0; i < count && !sites.empty(); ++i) {
        const auto index = ctx.random_int(static_cast<std::uint32_t>(sites.size()));
        const auto [p,face] = sites[index];
        sites[index] = sites.back();
        sites.pop_back();
        const auto old = ctx.block(p);
        const bool wet = old == blocks::water_source();
        if (!resin(old) && !old.is_air() && !wet) continue;
        const auto base = resin(old) ? old : BlockState::registered(registry::block(*type).default_state);
        const auto next = with(wet ? with(base,"waterlogged","true") : base,side(face),"true");
        if (next != old && set_block(ctx,p,next)) ctx.record(TraceKind::resin_grow,p,next.raw());
    }
}
} // namespace

bool resin(BlockState s) { return name(s) == "resin_clump"; }

void support(RuleContext& ctx, BlockPos pos, BlockState s) {
    auto next = s;
    bool left{};
    for (const auto d : all_directions) {
        if (property(s,side(d)) != "true") continue;
        const auto p = pos.relative(d);
        const auto block = ctx.world().contains_y(p.y) && within_border(p) ? ctx.block(p) : blocks::air();
        if (block.is_unloaded() || growth::holds_side(ctx, p, d)) left = true;
        else next = with(next,side(d),"false");
    }
    if (!left) {
        ctx.record(TraceKind::level_event, pos, 2001, s.raw()); // clicking_pops
        growth::drop_unsupported(ctx,pos,s);
        next = waterlogged(s) ? blocks::water_source() : blocks::air();
    }
    if (next != s) set_block(ctx,pos,next);
}

void struck(RuleContext& ctx, const Entity& e) {
    if (!creaking::bound(e)) return;
    const auto p = *tree(e).home;
    if (!ctx.world().contains_y(p.y) || !ctx.chunk_generation(chunk_of(p))) return;
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->heart || !matches(e,p,*box->heart) || box->heart->pulse) return;
    const auto id = e.id;
    ctx.block_entity(p)->heart.edit().pulse = 100;
    coat(ctx,p);
    ctx.record(TraceKind::heart_hit,p,id.value);
}

int signal(RuleContext& ctx, BlockPos p) {
    const auto* box = ctx.peek_block_entity(p);
    return box && box->heart ? box->heart->power : 0;
}

BlockState placement(RuleContext& ctx, BlockPos p, BlockState s) {
    return refresh(ctx,p,s,false);
}

void shape(RuleContext& ctx, BlockPos p, BlockState s) {
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->heart) return;
    const auto updated = refresh(ctx,p,s,box->heart->linked());
    if (updated != s) set_block(ctx,p,updated);
}

void remove(RuleContext& ctx, BlockPos p, bool by_player) {
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->heart || !box->heart->linked()) return;
    const auto link = *box->heart;
    const auto id = ctx.reserved_actor({link.high,link.low});
    const auto* body = id.value ? ctx.peek_entity(id) : nullptr;
    if (body && matches(*body,p,link)) detach(ctx,id,by_player);
}

bool advance(RuleContext& ctx, Entity& e) {
    auto& d = tree(e);
    const auto pos = block_of(e.position);
    if (d.crumbling) {
        if (!--d.crumbling) {
            ctx.record(TraceKind::creaking_fell,pos,e.id.value,e.mob().silent);
            return false;
        }
        return true;
    }
    if (!d.home || !e.mob().health) return true;
    const auto p = *d.home;
    if (!ctx.world().contains_y(p.y)) return false;
    if (!ctx.chunk_generation(chunk_of(p))) return true;
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->heart || !matches(e,p,*box->heart)) return false;
    // A creaking trapped in a player's body must not permanently block the heart.
    bool trapped = false;
    for (const auto& player : ctx.presences()) {
        if (player.spectator) continue;
        const auto x = player.position.x-e.position.x, z = player.position.z-e.position.z;
        const auto y = player.position.y-e.position.y;
        if (std::abs(x)<.45 && std::abs(z)<.45 && y >= -1.6 && y <= 1.1) trapped = true;
    }
    if (!trapped) d.trapped = 0;
    else if (++d.trapped >= 5) return false;
    return true;
}

void tick(RuleContext& ctx, BlockPos p, BlockState s) {
    const auto* box = ctx.peek_block_entity(p);
    if (!box || !box->heart) return;
    auto h = *box->heart;
    const auto old = h;
    // An idle generated heart needs no ticking countdown in the column.
    // Derive its phase from the position until there is activity to save.
    if (!h.linked() && !h.check && (ctx.now()+static_cast<std::uint32_t>(p.x)*31u+
        static_cast<std::uint32_t>(p.z))%20 != 0) return;
    const bool check = !h.check;
    if (check) {
        const auto next = refresh(ctx,p,s,h.linked());
        if (next != s && heart_block(next)) {
            set_block(ctx,p,next);
            if (ctx.block(p) != next) return;
            s = next;
        }
        if (!h.linked() && (!powered(s) || !night(ctx) || !ctx.difficulty() ||
            !ctx.game_rule("doMobSpawning") || !near_player(ctx,p))) return;
        h.check = 19 + ctx.random_int(5);
    } else --h.check;
    if (h.linked()) {
        const auto id = ctx.reserved_actor({h.high,h.low});
        const auto* e = id.value ? ctx.peek_entity(id) : nullptr;
        if (id.value && !e) return;
        if (!e || !matches(*e,p,h)) {
            if (++h.absent >= 30) h = {};
        } else if ((check && (!night(ctx) || !powered(s) || squared(e->position,p) > 34.*34.)) ||
                   !e->mob().health) {
            detach(ctx,id,false);
            h = {};
        } else {
            h.absent = 0;
            const auto feet = block_of(e->position);
            const auto dist = std::hypot(double(feet.x-p.x),double(feet.y-p.y),double(feet.z-p.z));
            h.power = static_cast<std::uint8_t>(std::max(0,15-static_cast<int>(dist*15./32.)));
            if (h.pulse) {
                --h.pulse;
                if (h.pulse >= 50 || (h.pulse && h.pulse % 10 == 0))
                    ctx.record(TraceKind::heart_hit,p,id.value,h.pulse);
            }
        }
    } else if (check && night(ctx) && powered(s)) {
        call(ctx,p,h);
    }
    if (h.linked() && !h.absent && !h.pulse && near_player(ctx,p) && !ctx.random_int(500))
        ctx.record(TraceKind::heart_idle,p);
    if (h == old) return;
    auto* out = ctx.block_entity(p);
    if (!out || !out->heart || *out->heart != old) return;
    out->heart.edit() = h;
    if (old.power != h.power) container_changed(ctx,p);
}

Plan place(RuleContext& ctx, const SetBlock& c, BlockState state, bool* changed) {
    if (ctx.bundle().rules->id != portal_rules || !heart_block(state) || c.spawner || c.program ||
        c.trial || c.treasure || c.hive || (c.heart && (!c.command_placement || !c.heart->portable())))
        return std::unexpected(ErrorCode::unsupported);
    const auto previous = ctx.block(c.pos);
    const auto* box = same_block(previous,state) ? ctx.peek_block_entity(c.pos) : nullptr;
    if (box && !box->heart) return std::unexpected(ErrorCode::unsupported);
    if (!box && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    if (box && previous == state && (!c.heart || box->heart == c.heart)) return [] {};
    return [&ctx,p=c.pos,state,contents=c.heart,changed] {
        set_block(ctx,p,state);
        if (!heart_block(ctx.block(p))) return;
        if (!ctx.peek_block_entity(p)) {
            ctx.create_block_entity(p,BlockType::other);
            ctx.block_entity(p)->heart.edit();
        }
        if (contents) {
            const auto previous = signal(ctx,p);
            ctx.block_entity(p)->heart = contents;
            if (previous) container_changed(ctx,p);
        }
        shape(ctx,p,ctx.block(p));
        if (changed) *changed = true;
    };
}
} // namespace circuit::gameplay::detail::hearts
