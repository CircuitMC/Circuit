// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "boat.hpp"
#include "growth.hpp"
#include "piston_motion.hpp"
#include "projectile_contact.hpp"
#include "sensor.hpp"
#include "wall_mount.hpp"
#include <map>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <optional>
#include <set>

namespace circuit::gameplay::detail {
namespace {
bool live(const RuleContext& ctx) { return ctx.bundle().rules->id == contracts::portal_rules; }

constexpr std::size_t push_limit = 12;
constexpr std::uint8_t move_ticks = 2;

bool sticky(BlockState s) { return s.is(BlockType::slime_block) || s.is(BlockType::honey_block); }

// A moved block set down takes the state its new neighbors give it (a note
// block's instrument).
BlockState settled(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (s.is(BlockType::note_block)) return tuned_note_block(ctx, pos, s);
    if (is_stairs(s)) return shaped_stairs(ctx, pos, s);
    return is_connector(s) ? joined_state(ctx, pos, s) : s;
}

// A moved block arrives without its water (both official servers; push_classes).
BlockState dried(BlockState s) {
    if (s.is(BlockType::trapdoor)) return s.with_level(static_cast<std::uint8_t>(s.level() & 1));
    if (is_coral_fan(s.type())) return s.with_flag(false);
    if (s.is(BlockType::rail)) return s.with_extra(0);
    if (!s.is(BlockType::other)) return s;
    auto props = registry::properties(s.registry_state());
    bool wet = false;
    for (auto& [key, value] : props)
        if (key == "waterlogged" && value == "true") value = "false", wet = true;
    if (!wet) return s;
    const auto block = registry::block_of(s.registry_state());
    const auto state = block ? registry::state_of(*block, props) : std::nullopt;
    return state ? BlockState::registered(*state) : s;
}
// Sticky blocks hold their neighbors, but slime and honey do not hold each other.
bool stick(BlockState a, BlockState b) {
    if ((a.is(BlockType::slime_block) && b.is(BlockType::honey_block)) || (a.is(BlockType::honey_block) && b.is(BlockType::slime_block)))
        return false;
    return sticky(a) || sticky(b);
}

// Structure discovery of the target version as observed in harness traces:
// a line runs from the sticky chain behind its origin through the origin and
// forward until air or a destroyable block; every sticky block in the list
// then branches into lines from its neighbors off the movement axis, in the
// game's direction order (down, up, north, south, west, east).
class Resolver {
public:
    // A pull leaves blocks that pistons only push.
    Resolver(RuleContext& ctx, BlockPos piston, Direction movement, bool pulling = false)
        : ctx_(ctx), piston_(piston), movement_(movement), pulling_(pulling) {}

    bool resolve(BlockPos start) {
        // Beyond the world border not even an empty cell takes the head.
        if (!border_.contains(start)) return false;
        const auto s = ctx_.block(start);
        if (s.is_air()) return true;
        if (!movable(s, start) || start == piston_) {
            if (destroyed_by_piston(s)) {
                destroyed.push_back(start);
                return true;
            }
            return false;
        }
        if (!line(start)) return false;
        for (std::size_t i = 0; i < moved.size(); ++i)
            if (sticky(ctx_.block(moved[i])) && !branches(moved[i])) return false;
        return true;
    }

    std::vector<BlockPos> moved;
    std::vector<BlockPos> destroyed;

private:
    bool contains(BlockPos p) const { return std::ranges::find(moved, p) != moved.end(); }
    // A block may leave the world border. One outside stays where it is.
    bool movable(BlockState s, BlockPos p) const {
        return is_movable(s) && !(pulling_ && push_only(s)) && border_.contains(p);
    }

    // Slime and honey do not drag a block that pistons only push (glazed
    // terracotta; random machines).
    bool slides(BlockState s) const { return live(ctx_) && push_only(s); }

    bool line(BlockPos origin) {
        auto state = ctx_.block(origin);
        if (state.is_air() || !movable(state, origin) || origin == piston_ || contains(origin)) return true;
        std::size_t count = 1;
        if (count + moved.size() > push_limit) return false;
        // Sticky blocks drag the chain behind them.
        while (sticky(state)) {
            const auto behind = origin.relative(contracts::opposite(movement_), static_cast<std::int32_t>(count));
            const auto bs = ctx_.block(behind);
            if (bs.is_air() || !stick(state, bs) || !movable(bs, behind) || slides(bs) || behind == piston_) break;
            if (++count + moved.size() > push_limit) return false;
            state = bs;
        }
        for (std::size_t k = count; k-- > 0;)
            moved.push_back(origin.relative(contracts::opposite(movement_), static_cast<std::int32_t>(k)));
        for (std::int32_t j = 1;; ++j) {
            const auto ahead = origin.relative(movement_, j);
            const auto as = ctx_.block(ahead);
            if (as.is_air()) return true;
            if (destroyed_by_piston(as) && border_.contains(ahead)) {
                destroyed.push_back(ahead);
                return true;
            }
            // What a pull moves pushes such a block too, if it does not hold it (left_cells).
            if (!(live(ctx_) ? is_movable(as) && border_.contains(ahead) : movable(as, ahead)) || ahead == piston_) return false;
            if (contains(ahead)) return true;
            if (moved.size() + 1 > push_limit) return false;
            moved.push_back(ahead);
        }
    }

    bool branches(BlockPos p) {
        for (auto d : contracts::all_directions) {
            if (d == movement_ || d == contracts::opposite(movement_)) continue;
            const auto n = p.relative(d);
            const auto ns = ctx_.block(n);
            if (ns.is_air() || !stick(ctx_.block(p), ns) || !movable(ns, n) || slides(ns) || n == piston_) continue;
            if (!line(n)) return false;
        }
        return true;
    }

    RuleContext& ctx_;
    BlockPos piston_;
    Direction movement_;
    bool pulling_;
    contracts::BorderEdges border_ = ctx_.border();
};

// Whether a block a piston set down can stay where it arrived: a head needs
// its base, a coral fan and a rail their support (both official servers;
// moved_arrivals).
bool stays(RuleContext& ctx, BlockPos pos, BlockState s) {
    switch (s.type()) {
    case BlockType::piston_head: return head_has_base(ctx, pos, s);
    case BlockType::coral_fan: case BlockType::coral_wall_fan: {
        const auto side = s.is(BlockType::coral_fan) ? Direction::down : contracts::opposite(s.facing());
        return face_sturdy(ctx, as_settled(ctx, pos.relative(side)), contracts::opposite(side));
    }
    case BlockType::rail: {
        const auto below = as_settled(ctx, pos.relative(Direction::down));
        return live(ctx) ? supports_diode(ctx, below) : supports_dust(ctx, below);
    }
    case BlockType::other:
        if (live(ctx) && (growth::dead_coral_plant(s) || (growth::living_coral(s) && growth::name_of(s).ends_with("_coral"))))
            return face_sturdy(ctx, as_settled(ctx, pos.relative(Direction::down)), Direction::up);
        // Sugar cane and cacti stay until their tick (updates.cpp).
        return !needs_support(s) || checks_later(s)
            || supported(s, [&](BlockPos o) { return as_settled(ctx, {pos.x + o.x, pos.y + o.y, pos.z + o.z}); }, ctx.bundle().schema.content_release,
                         [&] { return ctx.light(pos); });
    default: return true;
    }
}

// Writes of one piston action, in the target version's order. Every write
// but a destruction sends shape updates at once (observed in target-version
// traces); neighbor updates for the changed positions follow when a part of
// the action finishes, in first-write order.
class Edit {
public:
    explicit Edit(RuleContext& ctx) : ctx_(ctx) {}
    // Every write is recorded as it happens, including intermediate states.
    // A cell that is not `told` sends no neighbor updates of its own.
    void write(BlockPos p, BlockState s, bool shapes = true, bool told = true) {
        const auto before = ctx_.block(p);
        if (before == s) return;
        ctx_.write_block(p, s);
        ctx_.record(TraceKind::block_changed, p, before.raw(), s.raw());
        if (told && touched_.insert(p).second) {
            changed_.push_back(p);
            // Updates come from the block that was there (the moved block
            // at its old position, the destroyed block, the base).
            causes_[p] = before;
            if (live(ctx_) && before.is(BlockType::observer) && before.flag()) observers_[p] = before;
        }
        if (shapes) notify_shapes(ctx_, p);
    }
    // Replaces a block, and its block entity if any, with air.
    void clear(BlockPos p) {
        if (has_block_entity(ctx_.block(p).type())) ctx_.remove_block_entity(p);
        write(p, blocks::air());
    }
    // Replaces a block with the fluid it holds.
    void vacate(BlockPos p) {
        const auto s = ctx_.block(p);
        if (s.is_unloaded() || !ctx_.world().contains_y(p.y) || s.is(BlockType::water) || is_lava(s)) return;
        const auto left = waterlogged(s) ? blocks::water_source() : blocks::air();
        // What a block holds spills as if it was broken (bedrock_swap_more).
        if (ctx_.peek_block_entity(p)) {
            set_block(ctx_, p, left);
            return;
        }
        write(p, left);
    }
    // A block destroyed by the move: its drops spawned, then removed (the
    // order of both official servers' traces). The removal sends no shape
    // updates; the moving block written there next does (a door's upper
    // half breaks only then: door_more).
    void destroy(BlockPos p) {
        const auto s = ctx_.block(p);
        drop_items(ctx_, p, s);
        // A registry block's saved block entity goes with it.
        if (has_block_entity(s.type()) || (s.is(BlockType::other) && ctx_.peek_block_entity(p))) ctx_.remove_block_entity(p);
        write(p, blocks::air(), false);
        // On 1.21.4 it takes its signal along before anything moves, on 1.21.8
        // once the moving blocks stand (random_cells_b).
        if (live(ctx_)) {
            if (signal_first()) on_removed(ctx_, p, s);
            destroyed_.emplace_back(p, s);
        }
        if (!vibration::dampens(s)) vibration::block(ctx_, vibration::Event::block_destroy, p); // sensor_machines
    }
    // Places a moving piston that turns into `carried` after the move.
    void moving(BlockPos p, BlockState carried, Motion motion, bool sticky_type, bool told = true) {
        if (has_block_entity(ctx_.block(p).type())) ctx_.remove_block_entity(p);
        // What stands on a base that retracts asks for its motion at once (bearing).
        const auto state = blocks::moving_piston(motion.facing, sticky_type);
        const bool shapes = live(ctx_) && ctx_.block(p) != state;
        write(p, state, !live(ctx_), told);
        ctx_.create_block_entity(p, BlockType::moving_piston);
        auto* be = ctx_.block_entity(p);
        be->moving = carried.raw();
        be->motion = motion.pack();
        be->progress = 0;
        if (shapes) notify_shapes(ctx_, p);
    }
    // Ends a move at once: the carried block appears in place.
    void finish_moving(BlockPos p, BlockState carried) {
        ctx_.remove_block_entity(p);
        const auto arrived = settled(ctx_, p, dried(carried));
        // One that cannot stay there is gone without a drop; a rail is set down (unfit_arrivals).
        if (live(ctx_) && !arrived.is_air() && !arrived.is(BlockType::rail) && !stays(ctx_, p, arrived)) {
            write(p, blocks::air());
            return;
        }
        write(p, arrived);
        placed_.push_back(p);
    }
    // Moves a resolved structure one block along `dir`: destroyed blocks first,
    // then moving blocks from the last discovered to the first, then `head`
    // (if any), then vacated cells in hash order.
    void move(const Resolver& structure, Direction dir, Motion motion, std::optional<std::pair<BlockPos, BlockState>> head,
              bool head_sticky) {
        std::vector<BlockState> states;
        for (auto p : structure.moved) states.push_back(ctx_.block(p));
        for (auto it = structure.destroyed.rbegin(); it != structure.destroyed.rend(); ++it) destroy(*it);
        std::set<BlockPos> occupied;
        for (std::size_t i = structure.moved.size(); i-- > 0;) {
            const auto destination = structure.moved[i].relative(dir);
            // The free cell a structure moves into is told of it only when the
            // structure arrives (random machines).
            moving(destination, states[i], motion, false,
                   !live(ctx_) || std::ranges::contains(structure.moved, destination));
            occupied.insert(destination);
        }
        if (head) {
            moving(head->first, head->second, {motion.facing, motion.extending, true}, head_sticky);
            occupied.insert(head->first);
            causes_[head->first] = head->second;
        }
        std::vector<BlockPos> vacated;
        for (auto p : structure.moved)
            if (!occupied.contains(p)) vacated.push_back(p);
        const auto left = hash_order(vacated, structure.moved.size());
        for (auto p : left) {
            write(p, blocks::air(), !live(ctx_));
            // A shining observer tells the block behind it as it leaves (random_cells_b).
            if (const auto shone = observers_.find(p); shone != observers_.end()) {
                update_front(ctx_, p, contracts::opposite(shone->second.facing()), shone->second);
                observers_.erase(shone);
            }
        }
        // The cells left behind are all empty when the first is heard (left_cells).
        if (live(ctx_))
            for (auto p : left) notify_shapes(ctx_, p);
    }
    void finish() {
        for (auto p : placed_) on_placed(ctx_, p, ctx_.block(p), blocks::moving_piston(Direction::down, false));
        // Dust that climbed to a destroyed wire lets go before any neighbor
        // update (random_cells_b).
        for (const auto& [p, s] : destroyed_) {
            if (!signal_first()) on_removed(ctx_, p, s);
            indirect_shapes(ctx_, p, s);
        }
        destroyed_.clear();
        for (auto p : changed_) {
            // A shining observer that leaves tells the block behind it (random machines).
            if (const auto shone = observers_.find(p); shone != observers_.end())
                update_front(ctx_, p, contracts::opposite(shone->second.facing()), shone->second);
            notify_neighbors(ctx_, p, std::nullopt, causes_.at(p));
        }
        placed_.clear();
        changed_.clear();
        observers_.clear();
    }

private:
    [[nodiscard]] bool signal_first() const { return ctx_.bundle().protocol == 769; }

    RuleContext& ctx_;
    std::set<BlockPos> touched_;
    std::vector<BlockPos> changed_;
    std::map<BlockPos, BlockState> causes_;
    std::map<BlockPos, BlockState> observers_;
    std::vector<BlockPos> placed_;
    std::vector<std::pair<BlockPos, BlockState>> destroyed_;
};

bool extend(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto facing = s.facing();
    const auto head_pos = pos.relative(facing);
    const bool sticky_piston = s.is(BlockType::sticky_piston);
    Resolver structure(ctx, pos, facing);
    if (!structure.resolve(head_pos)) return false;
    Edit edit(ctx);
    edit.move(structure, facing, {facing, true, false},
              std::pair{head_pos, BlockState::of(BlockType::piston_head).with_facing(facing).with_flag(sticky_piston)},
              sticky_piston);
    // The structure's neighbor updates come before the base extends (a note
    // block beside the head plays first: block_event_order).
    edit.finish();
    if (live(ctx)) {
        // The base tells its neighbors before their shapes: dust on it breaks
        // before the dust beside it lets go (random machines).
        edit.write(pos, s.with_flag(true), false);
        edit.finish();
        notify_shapes(ctx, pos);
        return true;
    }
    edit.write(pos, s.with_flag(true));
    edit.finish();
    return true;
}

// A moving piston at `p` that this piston (facing `facing`) is still pushing.
std::optional<BlockState> pushed_block(RuleContext& ctx, BlockPos p, Direction facing) {
    if (!ctx.block(p).is(BlockType::moving_piston)) return std::nullopt;
    const auto* be = ctx.peek_block_entity(p);
    if (!be) return std::nullopt;
    const auto m = Motion::unpack(be->motion);
    if (!m.extending || m.source || m.facing != facing) return std::nullopt;
    return BlockState::decode(be->moving).value_or(blocks::air());
}

// `base` is what the piston becomes. A retraction can run on a piston that
// replaced the one it was queued for: the new piston's front goes, whatever
// stands there, while the base comes back as the event left it (both
// official servers; bedrock_swap, headless_pistons).
void retract(RuleContext& ctx, BlockPos pos, BlockState s, BlockState base, bool any_front) {
    const auto facing = s.facing();
    const auto head_pos = pos.relative(facing);
    const auto target = pos.relative(facing, 2);
    const bool sticky_piston = s.is(BlockType::sticky_piston);
    Edit edit(ctx);
    // A head still extending is removed first.
    if (ctx.block(head_pos).is(BlockType::moving_piston))
        if (const auto* be = ctx.peek_block_entity(head_pos)) {
            const auto m = Motion::unpack(be->motion);
            if (m.source && m.extending && m.facing == facing) edit.clear(head_pos);
        }
    edit.moving(pos, base, {facing, false, true}, sticky_piston);
    const auto head = ctx.block(head_pos);
    // Beside a block that is pulled the head goes unheard: its cell fills again (left_cells).
    bool unheard = false;
    if (head.is(BlockType::piston_head) && (any_front || head.facing() == facing)) {
        unheard = live(ctx) && sticky_piston && !pushed_block(ctx, target, facing);
        edit.write(head_pos, blocks::air(), !unheard);
    } else if (any_front && !sticky_piston) edit.vacate(head_pos);
    if (!sticky_piston) {
        edit.finish();
        return;
    }
    // Retracting before the push finished: the block is left where it was going.
    if (const auto carried = pushed_block(ctx, target, facing)) {
        edit.finish_moving(target, *carried);
    } else if (any_front || ctx.block(head_pos).is_air()) {
        const auto ts = ctx.block(target);
        bool pulled = false;
        // A block the piston can pull stays behind a front that blocks it,
        // and the front stays too. Otherwise the front goes.
        if (!ts.is_air() && is_movable(ts) && !push_only(ts)) {
            Resolver structure(ctx, pos, contracts::opposite(facing), true);
            pulled = structure.resolve(target);
            if (pulled) edit.move(structure, contracts::opposite(facing), {facing, false, false}, std::nullopt, false);
        } else if (any_front) edit.vacate(head_pos);
        if (unheard && !pulled) notify_shapes(ctx, head_pos);
    }
    edit.finish();
}
} // namespace

bool piston_powered(RuleContext& ctx, BlockPos pos, Direction facing) {
    constexpr std::array<Direction, 6> order{Direction::down, Direction::up, Direction::north,
                                             Direction::south, Direction::west, Direction::east};
    for (auto d : order)
        if (d != facing && signal_from(ctx, pos.relative(d), contracts::opposite(d)) > 0) return true;
    // Quasi-connectivity: power reaching the cell above also activates the piston.
    const auto above = pos.relative(Direction::up);
    for (auto d : order)
        if (d != Direction::down && signal_from(ctx, above.relative(d), contracts::opposite(d)) > 0) return true;
    return false;
}

void check_piston(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (!is_piston(s.type())) return;
    const bool powered = piston_powered(ctx, pos, s.facing());
    const auto param = static_cast<std::uint8_t>(s.facing());
    if (powered && !s.flag()) queue_block_event(ctx, {pos, s.type(), piston_event::extend, param});
    else if (!powered && s.flag()) queue_block_event(ctx, {pos, s.type(), piston_event::retract, param});
}

// A piston that extends or retracts plays its sound at a pitch drawn from
// the level random: one draw each time, after the move (both official
// servers' traces).
void run_piston_event(RuleContext& ctx, const BlockEvent& event, BlockState s) {
    const bool powered = piston_powered(ctx, event.pos, s.facing());
    if (event.event == piston_event::extend) {
        // One already out pushes again (bedrock_swap_more).
        if (!powered || (s.flag() && ctx.bundle().rules->id != contracts::portal_rules)) return;
        // A blocked piston waits for the next neighbor update.
        if (!extend(ctx, event.pos, s)) {
            ctx.record(TraceKind::piston_blocked, event.pos);
            return;
        }
        play_block_sound(ctx, event.pos, contracts::SoundEvent::piston_extend, s, 0.6f + ctx.random_float() * 0.25f);
        vibration::block(ctx, vibration::Event::block_activate, event.pos);
    } else if (event.event == piston_event::retract) {
        if (ctx.bundle().rules->id == contracts::portal_rules) {
            if (powered) {
                // The base stays out, or comes out again, without a head.
                if (!s.flag()) set_block_quiet(ctx, event.pos, s.with_flag(true));
                return;
            }
            retract(ctx, event.pos, s, s.with_flag(false).with_facing(static_cast<Direction>(event.param)), true);
        } else {
            if (!s.flag() || powered) return;
            retract(ctx, event.pos, s, s.with_flag(false), false);
        }
        play_block_sound(ctx, event.pos, contracts::SoundEvent::piston_contract, s, 0.6f + ctx.random_float() * 0.15f);
        vibration::block(ctx, vibration::Event::block_deactivate, event.pos);
    }
}

namespace {
using contracts::Vec3;
constexpr double step = 0.5;           // of a move, each tick
constexpr double push_margin = 0.01;   // beyond the moving shape
constexpr double piston_push_limit = 0.51; // a tick, on each axis

// Where a moving piston's block goes, and how far along it is (0 to 1).
struct Move {
    BlockState carried;
    Direction dir;
    bool moves;
    double progress;
    bool arm{}; // the head and stem a retracting base draws in
};
std::optional<Move> move_of(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return std::nullopt;
    const auto m = Motion::unpack(be->motion);
    const auto carried = BlockState::decode(be->moving).value_or(blocks::air());
    // A retracting piston's base stays where it is; pulled blocks move back.
    return Move{carried, m.extending ? m.facing : contracts::opposite(m.facing), m.extending || !m.source,
                std::min(1.0, static_cast<double>(be->progress) * step)};
}

// The arm of a retracting base: its head comes back into the base's cell
// from the next one (arms_draw_back, push_head, carry_honey).
std::optional<Move> arm_of(RuleContext& ctx, const Move& move) {
    if (move.moves || !is_piston(move.carried.type()) || !live(ctx)) return std::nullopt;
    // Of the base it carries, also where that was swapped in the meantime and
    // faces another way than the arm moves: sand lands on it, and it passes
    // over an item that lies lower (bedrock_swap_more).
    const auto head = BlockState::of(BlockType::piston_head).with_facing(move.carried.facing()).with_flag(move.carried.is(BlockType::sticky_piston))
                          .with_level(move.progress >= 1.0 ? 1 : 0);
    return Move{head, move.dir, false, move.progress, true};
}

std::vector<physics::Aabb> boxes_at(RuleContext& ctx, BlockPos pos, const Move& move) {
    std::vector<physics::Aabb> out;
    const auto o = contracts::offset(move.dir);
    const double back = move.moves || move.arm ? move.progress - 1.0 : 0.0;
    for (const auto& b : physics::collision_boxes(move.carried, ctx.bundle().schema.content_release))
        out.push_back(physics::Aabb{pos.x + b.min_x, pos.y + b.min_y, pos.z + b.min_z, pos.x + b.max_x, pos.y + b.max_y, pos.z + b.max_z}
                          .move(o.dx * back, o.dy * back, o.dz * back));
    return out;
}

// The space a box sweeps through moving `length` along `dir`.
physics::Aabb sweep(const physics::Aabb& b, Direction dir, double length) {
    switch (dir) {
    case Direction::east: return {b.max_x, b.min_y, b.min_z, b.max_x + length, b.max_y, b.max_z};
    case Direction::west: return {b.min_x - length, b.min_y, b.min_z, b.min_x, b.max_y, b.max_z};
    case Direction::up: return {b.min_x, b.max_y, b.min_z, b.max_x, b.max_y + length, b.max_z};
    case Direction::down: return {b.min_x, b.min_y - length, b.min_z, b.max_x, b.min_y, b.max_z};
    case Direction::south: return {b.min_x, b.min_y, b.max_z, b.max_x, b.max_y, b.max_z + length};
    case Direction::north: return {b.min_x, b.min_y, b.min_z - length, b.max_x, b.max_y, b.min_z};
    }
    return b;
}

// How far an entity's box must move along `dir` to leave the swept space.
double needed(const physics::Aabb& area, Direction dir, const physics::Aabb& e) {
    switch (dir) {
    case Direction::east: return area.max_x - e.min_x;
    case Direction::west: return e.max_x - area.min_x;
    case Direction::up: return area.max_y - e.min_y;
    case Direction::down: return e.max_y - area.min_y;
    case Direction::south: return area.max_z - e.min_z;
    case Direction::north: return e.max_z - area.min_z;
    }
    return 0.0;
}

physics::Aabb bounds(const std::vector<physics::Aabb>& boxes) {
    auto b = boxes.front();
    for (const auto& x : boxes)
        b = {std::min(b.min_x, x.min_x), std::min(b.min_y, x.min_y), std::min(b.min_z, x.min_z), std::max(b.max_x, x.max_x),
             std::max(b.max_y, x.max_y), std::max(b.max_z, x.max_z)};
    return b;
}

// Neither a stroke nor slime moves these (both official servers).
bool unmoved(EntityKind kind) {
    return kind == EntityKind::area_effect_cloud || kind == EntityKind::lightning_bolt || kind == EntityKind::ominous_item_spawner;
}

// Moves an entity as a piston does: against the blocks, at most 0.51 on
// each axis in one tick from all pistons together. What moves at `mover`, a
// block or a base's arm, lets through what it pushes itself, and so does what
// moves along with it: a body inside a cauldron goes with the wall behind it
// (hollow_blocks_move, arms_draw_back, bodies_between).
void piston_move(RuleContext& ctx, EntityId id, Vec3 push, std::optional<BlockPos> mover = {}) {
    auto* e = ctx.entity(id);
    if (e->piston_tick != ctx.now()) {
        e->piston_tick = ctx.now();
        e->piston_push = {};
    }
    const auto limit = [](double& total, double& v) {
        const double next = std::clamp(total + v, -piston_push_limit, piston_push_limit);
        v = next - total;
        total = next;
    };
    limit(e->piston_push.x, push.x);
    limit(e->piston_push.y, push.y);
    limit(e->piston_push.z, push.z);
    if (push == Vec3{}) return;
    if (e->hanging() && live(ctx)) return walls::pushed(ctx, id);
    const auto box = entity_box(*e);
    const auto start = e->position;
    auto p = start;
    auto v = e->velocity;
    Vec3 moved{};
    e->on_ground = move_entity_by(ctx, p, v, push, box.max_x - box.min_x, box.max_y - box.min_y, e, &moved, mover);
    if (e->kind != EntityKind::boat) entity_fell(ctx, *e, p, moved, e->on_ground);
    if (live(ctx) && e->fall_distance > 0.) {
        // The older release counts falls in single precision.
        if (ctx.bundle().protocol == 769) e->fall_distance = static_cast<float>(e->fall_distance);
    }
    e->velocity = v;
    if (p == start) return;
    const auto from = contracts::chunk_of(contracts::block_of(start));
    const auto to = contracts::chunk_of(contracts::block_of(p));
    if (from != to) ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value, contracts::pack_chunk(from), contracts::pack_chunk(to));
    // An arrow that leaves what it stuck in comes loose with a random part of
    // its speed (lift_kinds_b, carry_honey_b); on a floor that stays, so does
    // it (push_head_b).
    if (e->kind == EntityKind::arrow && e->arrow().in_ground && live(ctx) &&
        !projectile::touches_blocks(ctx, physics::Aabb{p.x, p.y, p.z, p.x, p.y, p.z}.inflate(.06, .06, .06), mover)) {
        e->arrow().in_ground = false;
        e->arrow().life = 0;
        auto random = own_random(*e);
        e->velocity.x *= random.next_float() * .2f;
        e->velocity.y *= random.next_float() * .2f;
        e->velocity.z *= random.next_float() * .2f;
        keep_random(*e, random);
    }
    ctx.relocate_entity(id, p);
    boats::moved(ctx, id);
}

// What pistons move in an area. Markers, interactions, displays and effect
// clouds stay where they are (push_head, push_slime, lift_kinds).
std::vector<EntityId> pushable(RuleContext& ctx, const physics::Aabb& area) {
    if (!live(ctx)) return entities_in_section_order(ctx, entities_intersecting(ctx, area));
    auto ids = all_in_section_order(ctx, entities_intersecting(ctx, area));
    std::erase_if(ids, [&](EntityId id) {
        const auto kind = ctx.peek_entity(id)->kind;
        return exhibit_kind(kind) || kind == EntityKind::area_effect_cloud;
    });
    return ids;
}

// Entities in the space the moving block sweeps through this step are
// pushed along to 0.01 beyond it (at most the step); a moving slime block
// also sets their speed along its motion to one block a tick (both official
// servers; piston_entities, slime_entities, item_piston_push).
void push_entities(RuleContext& ctx, BlockPos pos) {
    auto move = move_of(ctx, pos);
    if (!move) return;
    if (!move->moves) {
        // A retracting base moves what its arm meets, then pushes out what
        // its own cell holds.
        move = arm_of(ctx, *move);
        if (!move) return;
    }
    const auto boxes = boxes_at(ctx, pos, *move);
    if (boxes.empty()) return;
    const auto whole = bounds(boxes);
    const auto ahead = sweep(whole, move->dir, step);
    const physics::Aabb area{std::min(whole.min_x, ahead.min_x), std::min(whole.min_y, ahead.min_y), std::min(whole.min_z, ahead.min_z),
                             std::max(whole.max_x, ahead.max_x), std::max(whole.max_y, ahead.max_y), std::max(whole.max_z, ahead.max_z)};
    const bool slime = move->carried.is(BlockType::slime_block);
    const auto o = contracts::offset(move->dir);
    for (const auto id : pushable(ctx, area)) {
        auto* e = ctx.entity(id);
        if (!e || unmoved(e->kind)) continue;
        if (slime) {
            auto& v = e->velocity;
            if (o.dx != 0) v.x = o.dx;
            if (o.dy != 0) v.y = o.dy;
            if (o.dz != 0) v.z = o.dz;
        }
        const auto eb = entity_box(*e);
        double d = 0.0;
        for (const auto& b : boxes) {
            const auto swept = sweep(b, move->dir, step);
            if (!swept.intersects(eb)) continue;
            d = std::max(d, needed(swept, move->dir, eb));
            if (d >= step) break;
        }
        if (d <= 0.0) continue;
        const double amount = std::min(d, step) + push_margin;
        const auto mover = live(ctx) ? std::optional{pos} : std::nullopt;
        piston_move(ctx, id, {o.dx * amount, o.dy * amount, o.dz * amount}, mover);
        if (!move->arm) continue;
        e = ctx.entity(id);
        const physics::Aabb base{double(pos.x), double(pos.y), double(pos.z), pos.x + 1.0, pos.y + 1.0, pos.z + 1.0};
        if (!e || !base.intersects(entity_box(*e))) continue;
        const double out = std::min(needed(base, contracts::opposite(move->dir), entity_box(*e)) + push_margin, step) + push_margin;
        piston_move(ctx, id, {-o.dx * out, -o.dy * out, -o.dz * out}, mover);
    }
}

// Honey moving sideways then carries what stands on it: entities on the
// ground whose box meets the space from its top to 1.5 above its cell, with
// their position over the cell, move the step along with it (both official
// servers; honey_more).
void carry_stuck(RuleContext& ctx, BlockPos pos) {
    const auto move = move_of(ctx, pos);
    if (!move || !move->moves || !move->carried.is(BlockType::honey_block) || !contracts::is_horizontal(move->dir)) return;
    const auto boxes = boxes_at(ctx, pos, *move);
    if (boxes.empty()) return;
    const auto o = contracts::offset(move->dir);
    const double back = move->progress - 1.0;
    const physics::Aabb area = physics::Aabb{static_cast<double>(pos.x), bounds(boxes).max_y, static_cast<double>(pos.z),
                                             pos.x + 1.0, pos.y + 1.500001, pos.z + 1.0}
                                   .move(o.dx * back, 0.0, o.dz * back);
    for (const auto id : pushable(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (!e || !e->on_ground || unmoved(e->kind)) continue;
        const auto& p = e->position;
        if (p.x < area.min_x || p.x > area.max_x || p.z < area.min_z || p.z > area.max_z) continue;
        piston_move(ctx, id, {o.dx * step, 0.0, o.dz * step});
    }
}
} // namespace

bool moves_along(RuleContext& ctx, BlockPos mover, BlockPos other) {
    if (mover == other) return true;
    const auto by = move_of(ctx, mover), it = move_of(ctx, other);
    return by && it && it->progress < 1.0 && by->dir == it->dir && (it->moves || arm_of(ctx, *it));
}

std::span<const registry::Box> boxes_struck(RuleContext& ctx, BlockPos pos, BlockState s, std::vector<registry::Box>& room) {
    if (!s.is(BlockType::moving_piston) || !live(ctx)) return physics::collision_boxes(s, pos, ctx.bundle());
    return room = moving_block_boxes(ctx, pos);
}

std::vector<registry::Box> moving_block_boxes(RuleContext& ctx, BlockPos pos, bool with_moving) {
    std::vector<registry::Box> out;
    const auto move = move_of(ctx, pos);
    if (!move) return out;
    const auto add = [&](const Move& part) {
        for (const auto& b : boxes_at(ctx, pos, part))
            out.push_back({b.min_x - pos.x, b.min_y - pos.y, b.min_z - pos.z, b.max_x - pos.x, b.max_y - pos.y, b.max_z - pos.z});
    };
    if (const auto arm = arm_of(ctx, *move)) {
        auto base = *move;
        base.carried = base.carried.with_flag(true);
        add(base);
        if (with_moving) add(*arm);
    } else if (!move->moves || with_moving) add(*move);
    return out;
}

BlockState as_settled(RuleContext& ctx, BlockPos p) {
    const auto s = ctx.block(p);
    if (!s.is(BlockType::moving_piston)) return s;
    const auto* be = ctx.peek_block_entity(p);
    if (!be || be->progress < move_ticks) return s;
    return BlockState::decode(be->moving).value_or(s);
}

BlockState bearing(RuleContext& ctx, BlockPos p) {
    if (!live(ctx)) return ctx.block(p);
    const auto s = as_settled(ctx, p);
    if (!s.is(BlockType::moving_piston)) return s;
    const auto* be = ctx.peek_block_entity(p);
    if (!be) return s;
    const auto motion = Motion::unpack(be->motion);
    const auto base = BlockState::decode(be->moving).value_or(s);
    return motion.source && !motion.extending && is_piston(base.type()) ? base.with_flag(true) : s;
}

void tick_moving_piston(RuleContext& ctx, BlockPos pos) {
    auto* be = ctx.block_entity(pos);
    if (!be) return;
    if (be->progress < move_ticks) {
        // Entities are pushed from where the block stood, then it moves on.
        push_entities(ctx, pos); // `be` must not be used after entities move.
        carry_stuck(ctx, pos);
        ++ctx.block_entity(pos)->progress;
        return;
    }
    const auto carried = BlockState::decode(be->moving).value_or(blocks::air());
    const auto arrived = settled(ctx, pos, dried(carried));
    if (!stays(ctx, pos, arrived)) {
        // Set down without updates, then broken with its drops.
        const auto previous = ctx.block(pos);
        ctx.remove_block_entity(pos);
        ctx.write_block(pos, arrived);
        ctx.record(TraceKind::block_changed, pos, previous.raw(), arrived.raw());
        destroy_block(ctx, pos, false);
        return;
    }
    set_block(ctx, pos, arrived); // Removes the moving piston's block entity.
    // The block itself is updated last: a gate that arrives beside power
    // opens at once (piston_arrivals).
    if (live(ctx)) notify_single(ctx, pos, pos);
}

} // namespace circuit::gameplay::detail
