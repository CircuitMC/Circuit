// SPDX-License-Identifier: AGPL-3.0-only
#include "wall_mount.hpp"
#include "internal.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <array>
#include <algorithm>
#include <iterator>

namespace circuit::gameplay::detail::walls {
using namespace contracts;
namespace {
constexpr double half_depth = 1./32.;
enum class Support { missing, pending, present };

Support check(RuleContext& ctx, const Entity& actor) {
    const auto& d = actor.wall().object;
    if (d.fixed) return Support::present;
    const auto normal = offset(d.face);
    const bool art = actor.kind == EntityKind::painting;
    const int width = art ? d.painting().width() : 1;
    const int height = art ? d.painting().height() : 1;
    const auto box = bounds(actor);
    // Even extents have the extra cell above and to the left of the anchor.
    for (int row = -(height-1)/2; row <= height/2; ++row)
        for (int col = -(width-1)/2; col <= width/2; ++col) {
            const BlockPos pos{d.cell.x+normal.dz*col,d.cell.y+row,d.cell.z-normal.dx*col};
            const auto behind = pos.relative(opposite(d.face));
            if (!ctx.world().contains_y(pos.y) || !ctx.world().contains_y(behind.y) ||
                !within_border(pos) || !within_border(behind)) return Support::missing;
            const auto front = ctx.block(pos);
            const auto back = ctx.block(behind);
            if (front.is_unloaded() || back.is_unloaded()) return Support::pending;
            const auto state = physics::registry_state_of(back);
            if (!(state && registry::solid(*state)) &&
                !(normal.dy == 0 && (back.is(BlockType::repeater) || back.is(BlockType::comparator))) &&
                !(normal.dy != 0 && face_sturdy(ctx, back,d.face))) return Support::missing;
            for (const auto& q : physics::collision_boxes(front,ctx.bundle().schema.content_release))
                if (box.intersects(physics::Aabb{pos.x+q.min_x,pos.y+q.min_y,pos.z+q.min_z,
                                                pos.x+q.max_x,pos.y+q.max_y,pos.z+q.max_z})) return Support::missing;
        }
    for (auto id : entities_intersecting(ctx,box))
        if (id != actor.id)
            if (const auto* other = ctx.peek_entity(id); other && other->hanging()) return Support::missing;
    return Support::present;
}

struct Variants {
    std::array<Hung,256> keys{};
    int count{};
};

Variants choices(RuleContext& ctx, Entity& actor) {
    auto& d = actor.wall().object;
    Variants out;
    int largest{};
    // A single support query covers every canvas of the same size.
    bool seen[17][17]{}, fits[17][17]{};
    const auto consider = [&](Hung art) {
        const int width = art.width(), height = art.height(), area = width*height;
        if (area < largest || out.count == std::ssize(out.keys)) return;
        if (!seen[width][height]) {
            seen[width][height] = true;
            d.hang(art);
            actor.position = d.center(true);
            fits[width][height] = within_border(actor.position) && can_hang(ctx,actor);
        }
        if (!fits[width][height]) return;
        if (area > largest) out.count = 0;
        largest = area;
        out.keys[out.count++] = art;
    };
    if (const auto* data = ctx.data(); data && data->placeable_paintings) {
        for (const auto art : *data->placeable_paintings) consider(art);
        return out;
    }
    for (unsigned i = 0; i < std::size(paintings); ++i)
        if (paintings[i].placeable && (i != 14 || ctx.bundle().protocol == 772)) consider({static_cast<std::uint8_t>(i)});
    return out;
}

void cue(RuleContext& ctx, TraceKind kind, const Entity& actor) {
    const auto& d = actor.wall().object;
    if (d.silent) return;
    const auto key = unsigned(std::to_underlying(d.face)) | (unsigned(d.variant) << 3) |
                     (actor.kind == EntityKind::painting ? unsigned(d.rotation) << 16 : 0u);
    ctx.record(kind,d.cell,actor.id.value,actor.kind == EntityKind::glow_item_frame,key);
}

std::optional<std::int32_t> chart(const GameData* data, const ItemStack& item) {
    if (item.empty() || item.item != items::filled_map || !data || !data->int_component) return {};
    return data->int_component(item.components, "map_id");
}

void attachment(RuleContext& ctx, const Entity& actor, bool remove) {
    const auto& frame = actor.wall().object;
    const auto id = chart(ctx.data(), frame.item);
    if (!id) return;
    const auto angle = frame.face == Direction::north ? 180 : frame.face == Direction::south ? 0 :
                       frame.face == Direction::west ? 90 : -90;
    MapFrame entry{frame.cell, angle, static_cast<std::int32_t>(actor.id.value)};
    if (!remove && ctx.dimension() == DimensionId::the_nether)
        entry.facing = ceiling_heading(ctx.sky().day_time);
    ctx.track_frame(*id, entry, remove);
}

bool detach(RuleContext& ctx, const Entity& actor, bool creative, bool whole) {
    const auto id = actor.id;
    const bool art = actor.kind == EntityKind::painting;
    const auto& d = actor.wall().object;
    const bool drops = !creative && ctx.game_rule("doEntityDrops");
    const unsigned slots = drops ? unsigned(whole)+unsigned(!d.item.empty() && d.chance > 0.f) : 0;
    if (slots && (!ctx.final_ids() || !ctx.can_spawn_linked(slots))) return false;
    // Its items come out before the wall, level with it (hanging_moves).
    const auto normal = offset(d.face);
    constexpr double out = .15f;
    const Vec3 at{actor.position.x+out*normal.dx,actor.position.y,actor.position.z+out*normal.dz};
    const auto drop = [&](const ItemStack& stack) {
        const auto dx = ctx.random_double()*.2-.1;
        const auto dz = ctx.random_double()*.2-.1;
        spawn_dropped(ctx,block_of(at),at,{dx,.2,dz},stack,10);
    };
    if (whole) {
        cue(ctx,art ? TraceKind::painting_break : TraceKind::frame_break,actor);
        ctx.record(TraceKind::entity_removed,block_of(actor.position),id.value,std::to_underlying(RemovalReason::hurt));
        ctx.remove_entity(id);
        if (drops) drop(ItemStack{art ? items::painting : actor.kind == EntityKind::glow_item_frame
                                  ? items::glow_item_frame : items::item_frame,1});
    } else {
        attachment(ctx, actor, true);
        cue(ctx,TraceKind::frame_empty,actor);
        ctx.entity(id)->wall().object.item = {};
    }
    // Whether the framed item drops is up to the frame's own random.
    if (drops && !d.item.empty() && own_random(actor).next_float() < d.chance) drop(d.item);
    if (!art) container_changed(ctx,d.cell);
    return true;
}
} // namespace

physics::Aabb bounds(const Entity& e) noexcept {
    const auto& d = e.wall().object;
    const auto n = offset(d.face);
    const bool art = e.kind == EntityKind::painting;
    const auto w = art ? d.painting().width()*.5 : .375;
    const auto h = art ? d.painting().height()*.5 : .375;
    const auto x = n.dx ? half_depth : w;
    const auto y = n.dy ? half_depth : h;
    const auto z = n.dz ? half_depth : w;
    const auto& p = e.position;
    return {p.x-x,p.y-y,p.z-z,p.x+x,p.y+y,p.z+z};
}

bool can_hang(RuleContext& ctx, const Entity& actor) {
    return actor.hanging() && actor.wall().valid(actor.kind) && check(ctx,actor) == Support::present;
}

std::optional<Placement> placement(RuleContext& ctx, BlockPos pos, Direction face, const ItemStack& stack) {
    const bool art = stack.item == items::painting;
    const bool glow = stack.item == items::glow_item_frame;
    if (stack.empty() || (!art && !glow && stack.item != items::item_frame) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(1)) return {};
    Entity actor{art ? EntityKind::painting : glow ? EntityKind::glow_item_frame : EntityKind::item_frame};
    auto& d = actor.wall().object;
    d.cell = pos;
    d.face = face;
    if (!d.valid(art)) return {};
    int count{};
    if (art) {
        const auto opts = choices(ctx,actor);
        if (!opts.count) return {};
        count = opts.count;
        d.hang(opts.keys[ctx.preview_level_random().next_int(count)]);
    }
    actor.position = d.center(art);
    if (!art && !can_hang(ctx,actor)) return {};
    return Placement{std::move(actor),count};
}

void place(RuleContext& ctx, const Placement& plan) {
    const auto& prototype = plan.actor;
    const bool art = prototype.kind == EntityKind::painting;
    if (art) (void)ctx.random_int(plan.choices);
    const auto id = ctx.spawn_entity(prototype);
    const auto& actor = *ctx.peek_entity(id);
    record_spawn(ctx,id,actor);
    cue(ctx,art ? TraceKind::painting_place : TraceKind::frame_place,actor);
    if (!art) container_changed(ctx,prototype.wall().object.cell);
}

void removed(RuleContext& ctx, EntityId id) {
    const auto* actor = ctx.peek_entity(id);
    if (actor && actor->hanging() && actor->kind != EntityKind::painting)
        attachment(ctx, *actor, true);
}

void turn(RuleContext& ctx, EntityId id, Entity& actor) {
    // Imported frames can have a new entity number after a load.
    if (actor.kind != EntityKind::painting && actor.tick_count % 10 == 0)
        attachment(ctx, actor, false);
    if (actor.tick_count != UINT32_MAX) ++actor.tick_count;
    auto& p = actor.wall();
    if (p.fire > 0) --p.fire;
    if (p.object.fixed || p.support_ticks++ < 100) return;
    p.support_ticks = 0;
    const auto result = check(ctx,actor);
    if (result == Support::pending) p.support_ticks = 100;
    else if (result == Support::missing) {
        const Entity saved = actor;
        if (!detach(ctx,saved,false,true))
            if (auto* live = ctx.entity(id)) live->wall().support_ticks = 100;
    }
}

void pushed(RuleContext& ctx, EntityId id) {
    const auto* actor = ctx.peek_entity(id);
    if (!actor || !actor->hanging() || actor->wall().object.fixed) return;
    const Entity saved = *actor;
    detach(ctx,saved,false,true);
}

bool strike(RuleContext& ctx, EntityId id, bool creative, bool explosion) {
    const auto* actor = ctx.peek_entity(id);
    if (!actor || !actor->hanging()) return false;
    const auto& d = actor->wall().object;
    if (!creative && (d.fixed || d.invulnerable)) return false;
    const Entity saved = *actor;
    return detach(ctx,saved,creative,explosion || d.item.empty());
}

bool use(RuleContext& ctx, EntityId id, PlayerKey key, std::uint8_t slot, bool creative) {
    const auto* actor = ctx.peek_entity(id);
    const auto* inv = ctx.peek_player(key);
    if (!actor || !actor->hanging() || actor->kind == EntityKind::painting ||
        actor->wall().object.fixed || !inv || slot >= inv->slots.size()) return false;
    const auto cell = actor->wall().object.cell;
    const auto held = inv->slots[slot];
    if (!actor->wall().object.item.empty()) {
        cue(ctx,TraceKind::frame_rotate,*actor);
        auto& d = ctx.entity(id)->wall().object;
        d.rotation = (d.rotation+1)%8;
        vibration::block(ctx, vibration::Event::block_change, cell, key);
    } else {
        if (held.empty()) return false;
        if (const auto number = chart(ctx.data(), held)) {
            const auto* map = ctx.peek_map(*number);
            if (map && !map->room_for_marker() &&
                std::ranges::find(map->frames, cell, &MapFrame::pos) == map->frames.end()) return false;
        }
        cue(ctx,TraceKind::frame_add,*actor);
        auto& d = ctx.entity(id)->wall().object;
        d.item = held;
        d.item.count = 1;
        attachment(ctx, *ctx.peek_entity(id), false);
        if (!creative) {
            auto& inventory = ctx.player(key);
            auto& stack = inventory.slots[slot];
            if (!--stack.count) stack = {};
            record_slot(ctx,inventory,slot);
        }
    }
    container_changed(ctx,cell);
    return true;
}

int output(RuleContext& ctx, BlockPos pos, Direction face) {
    int result = -1;
    for (auto id : ctx.entities_in_cells(pos,pos)) {
        const auto* actor = ctx.peek_entity(id);
        if (!actor || !actor->hanging() || actor->kind == EntityKind::painting) continue;
        const auto& d = actor->wall().object;
        if (d.face != face || d.cell != pos) continue;
        if (result >= 0) return -1;
        result = d.item.empty() ? 0 : d.rotation+1;
    }
    return result;
}
} // namespace circuit::gameplay::detail::walls
