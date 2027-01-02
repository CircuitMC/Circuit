// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/actor_action.hpp>
#include "placement_cell.hpp"
#include "loot_grant.hpp"
#include "command_tick.hpp"
#include "internal.hpp"
#include "state_ward.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/block_result.hpp>
#include <circuit/gameplay/placement.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/structure_window.hpp>
#include <algorithm>
#include <bit>
#include <set>
#include <stdexcept>

namespace circuit::gameplay {
namespace {
using namespace contracts;

// All destination permissions and capacities are checked before touching
// the world. Keys may repeat within a list or in later store modifiers.
bool reserve_targets(const StoredPlacement& body, const Scoreboard& scores, StorageWriter writer,
                     PlacementBudget& budget) {
    std::set<ScoreKey> fresh;
    for (const auto& target : body.stores) {
        if (const auto* keys = std::get_if<std::vector<ScoreKey>>(&target.target)) {
            if (keys->size() > budget.targets) return false;
            budget.targets -= keys->size();
            for (const auto& key : *keys) {
                const auto old = scores.get({key.holder(), key.objective()});
                if (old) continue;
                if (old.error() != ScoreError::missing_score) return false;
                fresh.insert(key);
            }
        } else if (std::holds_alternative<StoreBlock>(target.target)) {
            if (!budget.targets) return false;
            --budget.targets;
        } else {
            if (!budget.targets || !budget.storage || !writer) return false;
            --budget.targets;
            --budget.storage;
        }
    }
    return fresh.size() <= Scoreboard::max_scores - scores.size();
}

struct Assignment {
    std::optional<CommandStore> draft;
    std::vector<std::optional<NumberWrite>> writes;
    std::size_t bytes{};
};

std::optional<Assignment> assign(const StoredPlacement& body, StorageWriter writer, bool modern, const CommandStore& store,
                                 std::int32_t count, std::size_t budget, bool accepted_zero = false) {
    Assignment result;
    // An operation can succeed with zero, so its branches test success.
    const auto gate = body.operation ? static_cast<std::int32_t>(accepted_zero) : count;
    for (const auto& target : body.stores) {
        const auto* path = std::get_if<StorePath>(&target.target);
        if (!path) continue;
        if (!target.active(gate)) {
            result.writes.emplace_back();
            continue;
        }
        if (!result.draft) result.draft = store;
        const auto current = result.draft->get(path->id);
        auto update = writer(*path, current, target.value(count, accepted_zero || (!body.operation && count != 0)), modern);
        if (!update) return {};
        if (update->saved == current) {
            result.writes.emplace_back();
            continue;
        }
        const auto bytes = update->saved.bytes().size() + (update->live ? update->live->bytes().size() : 0);
        if (bytes > budget - result.bytes || !result.draft->apply({path->id, update->saved})) return {};
        result.bytes += bytes;
        result.writes.push_back(std::move(update));
    }
    return result;
}

// Fill execution visits y, z and x in that order, including reversed
// diagonals. A prepared change list must preserve this trace order.
struct Box {
    BlockPos first, last;
    explicit Box(const StoredPlacement& body)
        : first{std::min(body.from.x, body.to.x), std::min(body.from.y, body.to.y), std::min(body.from.z, body.to.z)},
          last{std::max(body.from.x, body.to.x), std::max(body.from.y, body.to.y), std::max(body.from.z, body.to.z)} {}

    bool contains(BlockPos p) const {
        return first.x <= p.x && p.x <= last.x && first.y <= p.y && p.y <= last.y && first.z <= p.z && p.z <= last.z;
    }
    bool visit(auto&& fn) const {
        for (auto y = first.y; y <= last.y; ++y)
            for (auto z = first.z; z <= last.z; ++z)
                for (auto x = first.x; x <= last.x; ++x)
                    if (!fn(BlockPos{x, y, z})) return false;
        return true;
    }
};

// Keep this allowlist in sync with set_block, on_placed, on_removed,
// neighbor_changed and shape updates. These states have no block
// entity, attachment, fluid or indirect notification of their own.
bool inert(BlockState state) {
    return state.is_air() || state.is(BlockType::stone) || state.is(BlockType::glass) || state.is(BlockType::obsidian);
}

std::optional<std::vector<BlockPos>> prepare_inert(RuleContext& ctx, const StoredPlacement& body, const Box& box) {
    const auto next = BlockState::decode(body.state);
    if (!next || !inert(*next) || ctx.updater().running) return {};
    std::vector<BlockPos> changes;
    changes.reserve(body.volume());
    if (!box.visit([&](BlockPos pos) {
            const auto old = ctx.block(pos);
            if (!inert(old) || ctx.peek_block_entity(pos)) return false;
            if (old == *next) return true;
            // A reaction outside the fill can reach an unvisited cell.
            // Every interior neighbor is checked by the enclosing pass.
            for (const auto direction : all_directions) {
                const auto outside = pos.relative(direction);
                if (!box.contains(outside) && (!inert(ctx.block(outside)) || ctx.peek_block_entity(outside))) return false;
            }
            changes.push_back(pos);
            return true;
        })) return {};
    return changes;
}

PlacementStatus check(RuleContext& ctx, const StoredPlacement& body, std::int32_t limit,
                      std::vector<contracts::ChunkPos>& borrowed, StructureWindow& structures) {
    for (const auto pos : {body.from, body.to}) {
        if (!within_border(pos) || !ctx.chunk_generation(chunk_of(pos))) return PlacementStatus::unloaded;
        if (!in_world(ctx.world(), pos)) return PlacementStatus::outside;
    }
    if (body.fill && std::cmp_greater(body.volume(), limit)) return PlacementStatus::too_many;
    if (body.volume() > StoredPlacement::max_fill) return PlacementStatus::capacity;
    const auto first = chunk_of(body.from), last = chunk_of(body.to);
    for (auto z = std::min(first.z, last.z); z <= std::max(first.z, last.z); ++z)
        for (auto x = std::min(first.x, last.x); x <= std::max(first.x, last.x); ++x)
            if (!ctx.chunk_generation({x, z})) borrowed.push_back({x, z});
    if (!borrowed.empty() && !ctx.placement_columns(borrowed, RuleContext::PlacementPass::check, structures))
        return PlacementStatus::unavailable;
    // An existing block entity can refuse the new state in any cell, for
    // example a jukebox whose disc the state would hide. The columns still
    // to be borrowed cannot be read before the placement enters them.
    SetBlock cell{body.from, body.state, {}, true, body.spawner, body.program};
    const auto accepts = [&](BlockPos pos) {
        cell.pos = pos;
        return !ctx.chunk_generation(chunk_of(pos)) || detail::placement_cell(ctx, cell, true).has_value();
    };
    const auto next = BlockState::decode(body.state);
    if (!accepts(body.from) || (body.fill && !(next && inert(*next)) && !Box(body).visit(accepts)))
        return PlacementStatus::unavailable;
    return PlacementStatus::placed;
}
} // namespace

PlacementResult apply_stored_placement(RuleContext& ctx, std::uint64_t admission, const StoredPlacement& body,
                                        Scoreboard& scores, CommandStore& store, PlacementBudget& budget,
                                        StorageWriter writer, bool early) {
    PlacementResult result;
    result.limit = ctx.game_rule("commandModificationBlockLimit");
    const auto finish = [&](PlacementStatus status) {
        result.status = status;
        ctx.record(TraceKind::placement_result, body.from, admission, result.changed, static_cast<std::uint64_t>(status));
        return std::move(result);
    };
    const auto reject = [&](PlacementStatus status) {
        const auto code = status == PlacementStatus::capacity ? ErrorCode::capacity_exceeded : ErrorCode::unsupported;
        ctx.record(TraceKind::command_rejected, {}, admission, static_cast<std::uint64_t>(code));
        return finish(status);
    };
    const auto size = body.volume();
    if (!body.valid(ctx.dimension()) || !ctx.bundle().rules || ctx.bundle().rules->id != portal_rules)
        return reject(PlacementStatus::unavailable);
    if (body.work() > budget.cells || !reserve_targets(body, scores, writer, budget)) return reject(PlacementStatus::capacity);
    const auto commit = [&](Assignment updates, bool ok) {
        if (updates.draft) store = std::move(*updates.draft);
        budget.bytes -= updates.bytes;
        result.storage = std::move(updates.writes);
        const auto count = static_cast<std::int32_t>(result.changed);
        const auto gate = body.operation ? static_cast<std::int32_t>(ok) : count;
        for (const auto& target : body.stores) {
            if (!target.active(gate)) continue;
            if (const auto* block = std::get_if<StoreBlock>(&target.target)) {
                const auto* box = ctx.peek_block_entity(block->pos);
                if (!box) continue;
                const auto edit = command_cell::result_change(*box, *block, target.value(count, ok));
                if (edit)
                    if (auto commit = command_cell::change(ctx, *edit)) (*commit)();
                continue;
            }
            if (const auto* keys = std::get_if<std::vector<ScoreKey>>(&target.target))
                for (const auto& key : *keys)
                    if (!scores.set({key.holder(), key.objective()}, target.value(count, ok)))
                        throw std::logic_error("score assignment preflight changed");
        }
    };
    // Runs the changes of a plan, and takes them back if they leave a body or
    // a player that could not be saved. The stores then see a failure.
    const auto judged = [&](auto&& apply) {
        StateWard ward(ctx);
        apply();
        return ward.settle();
    };
    const auto refuse = [&] {
        if (auto updates = assign(body, writer, ctx.bundle().protocol == 772, store, 0, budget.bytes, false))
            commit(std::move(*updates), false);
        return finish(PlacementStatus::unchanged);
    };
    if (body.effect) {
        auto plan = detail::plan_effect(ctx, body.actors, *body.effect);
        const auto n = plan ? plan->changed : 0;
        auto updates = assign(body, writer, ctx.bundle().protocol == 772, store, n, budget.bytes, n != 0);
        if (!updates) return reject(PlacementStatus::capacity);
        budget.cells -= body.work();
        ctx.record(TraceKind::command_applied, {}, admission);
        if (plan && !judged(plan->apply)) return refuse();
        result.changed = n;
        commit(std::move(*updates), n != 0);
        return finish(n ? PlacementStatus::placed : PlacementStatus::unchanged);
    }
    if (!body.actors.empty()) {
        auto plan = animal::plan_kill(ctx, body.actors);
        const auto n = plan ? static_cast<std::int32_t>(body.actors.size()) : 0;
        auto updates = assign(body, writer, ctx.bundle().protocol == 772, store, n, budget.bytes, plan.has_value());
        if (!updates) return reject(PlacementStatus::capacity);
        budget.cells -= body.work();
        ctx.record(TraceKind::command_applied, {}, admission);
        if (plan) {
            if (!judged(*plan)) return refuse();
            result.changed = n;
        }
        commit(std::move(*updates), plan.has_value());
        return finish(plan ? PlacementStatus::placed : PlacementStatus::unchanged);
    }
    if (body.operation) {
        auto plan = body.read && !detail::still_holds(ctx, *body.read)
            ? operation::Planned{operation::refused(OperationFault::missing)}
            : operation::plan(ctx, *body.operation, scores, {body.from, static_cast<std::int64_t>(ctx.now()) - early}, budget);
        if (!plan) return reject(plan.error());
        const auto value = plan->success ? plan->value : 0;
        auto updates = assign(body, writer, ctx.bundle().protocol == 772, store, value, budget.bytes, plan->success);
        if (!updates) return reject(PlacementStatus::capacity);
        budget.cells -= plan->work;
        ctx.record(TraceKind::command_applied, {}, admission);
        if ((plan->success || plan->always) && plan->apply && !judged(plan->apply)) {
            result.operation = {static_cast<std::uint8_t>(OperationFault::unsupported), {}};
            return refuse();
        }
        result.changed = std::bit_cast<std::uint32_t>(value);
        result.operation = std::move(plan->reply);
        const bool ok = plan->success;
        commit(std::move(*updates), ok);
        return finish(ok ? PlacementStatus::placed : PlacementStatus::unchanged);
    }
    if (body.summon) {
        const auto& actor = body.summon.command();
        if (!supports_extension(actor, ctx.bundle().rules->id, ctx.bundle().id))
            return reject(PlacementStatus::unavailable);
        auto plan = plan_summon(ctx, actor.body);
        auto updates = assign(body, writer, ctx.bundle().protocol == 772, store,
                              plan ? 1 : 0, budget.bytes, plan.has_value());
        if (!updates) return reject(PlacementStatus::capacity);
        budget.cells -= body.work();
        ctx.record(TraceKind::command_applied, {}, admission);
        if (plan) {
            if (!judged(*plan)) return refuse();
            result.changed = 1;
        }
        commit(std::move(*updates), plan.has_value());
        return finish(plan ? PlacementStatus::placed : PlacementStatus::unchanged);
    }
    if (body.loot) {
        auto plan = detail::prepare_loot(ctx, *body.loot, body.from,
                                         std::min(budget.cells, StoredPlacement::max_cells));
        if (!plan && plan.error() == ErrorCode::capacity_exceeded) return reject(PlacementStatus::capacity);
        if (!plan && plan.error() == ErrorCode::unsupported) return reject(PlacementStatus::unavailable);
        const auto count = plan ? plan->count : 0u;
        auto updates = assign(body, writer, ctx.bundle().protocol == 772, store,
                              static_cast<std::int32_t>(count), budget.bytes, plan.has_value());
        if (!updates) return reject(PlacementStatus::capacity);
        budget.cells -= plan ? plan->work : body.work();
        ctx.record(TraceKind::command_applied, {}, admission);
        if (plan) {
            if (!judged(plan->apply)) return refuse();
            result.changed = count;
            result.single = std::move(plan->single);
        }
        commit(std::move(*updates), plan.has_value());
        return finish(plan ? PlacementStatus::placed : PlacementStatus::unchanged);
    }
    budget.cells -= body.work();
    std::vector<contracts::ChunkPos> borrowed;
    StructureWindow structures;
    auto status = check(ctx, body, result.limit, borrowed, structures);
    if (status == PlacementStatus::unavailable || status == PlacementStatus::capacity) return reject(status);

    // A conditional edit can inspect a value written earlier to the
    // same document. If that value depends on the exact fill count,
    // both endpoints can be valid while an interior result is invalid.
    // Bound the entire projection before decoding even the first path.
    const Box box(body);
    std::optional<std::vector<BlockPos>> prepared;
    bool varying{};
    std::size_t active{};
    if (status == PlacementStatus::placed && size > 1 && body.conditional()) {
        for (const auto& target : body.stores) {
            if (!std::holds_alternative<StorePath>(target.target) || !target.active(1)) continue;
            ++active;
            if (target.when == StoreWhen::always && !target.success) varying = true;
        }
        if (varying && borrowed.empty()) {
            prepared = prepare_inert(ctx, body, box);
            if (prepared) varying = false;
        }
        if (varying) {
            if (size - 1 > budget.storage / active) return reject(PlacementStatus::capacity);
            budget.storage -= (size - 1) * active;
        }
    }
    const bool modern = ctx.bundle().protocol == 772;
    auto zero = assign(body, writer, modern, store, 0, budget.bytes);
    if (!zero) return reject(PlacementStatus::capacity);
    std::optional<Assignment> full;
    std::vector<Assignment> interior;
    if (status == PlacementStatus::placed) {
        auto remaining = budget.bytes - (varying ? zero->bytes : 0);
        // Validate both arms even on a known no-op. For a positive
        // prepared result only its exact projection can ever be used.
        const auto positive = prepared && !prepared->empty() ? prepared->size() : size;
        full = assign(body, writer, modern, store, static_cast<std::int32_t>(positive), remaining);
        if (!full) return reject(PlacementStatus::capacity);
        if (varying) {
            remaining -= full->bytes;
            interior.reserve(size - 1);
            for (std::size_t i = 1; i < size; ++i) {
                auto trial = assign(body, writer, modern, store, static_cast<std::int32_t>(i), remaining);
                if (!trial) return reject(PlacementStatus::capacity);
                remaining -= trial->bytes;
                // Keep only validated writes, never a whole command
                // store per possible count.
                trial->draft.reset();
                interior.push_back(std::move(*trial));
            }
        }
    }
    ctx.record(TraceKind::command_applied, {}, admission);
    if (status == PlacementStatus::placed) {
        // No further rejection can escape between the two passes.
        // An executor failure invalidates the entire tick as usual.
        if (!borrowed.empty() && !ctx.placement_columns(borrowed, RuleContext::PlacementPass::enter, structures))
            throw std::logic_error("placement load preflight changed");
        SetBlock cell{body.from, body.state, {}, true, body.spawner, body.program};
        const auto place = [&](BlockPos pos) {
            cell.pos = pos;
            const auto placed = detail::placement_cell(ctx, cell, false);
            // Updates of earlier cells and a borrowed column can still
            // present a cell that refuses. It stays as it is.
            if (placed) result.changed += *placed;
            return true;
        };
        if (prepared) {
            // Use the original setter even for inert cells. It owns
            // trace emission, dirty marks and neighbor notification.
            for (const auto pos : *prepared) place(pos);
            if (result.changed != prepared->size()) throw std::logic_error("prepared fill changed");
        } else box.visit(place);
        if (!borrowed.empty() && !ctx.placement_columns(borrowed, RuleContext::PlacementPass::leave, structures))
            throw std::logic_error("placement column release failed");
        if (!result.changed) status = PlacementStatus::unchanged;
    }
    std::optional<Assignment> updates;
    if (!result.changed) updates = std::move(zero);
    else if (result.changed == size) updates = std::move(full);
    else if (varying) {
        // Rebuild the selected draft from saved bytes in input order.
        // The external writer is never called after a conditional fill.
        updates = std::move(interior.at(result.changed - 1));
        updates->draft = store;
        std::size_t index{};
        for (const auto& target : body.stores) {
            const auto* path = std::get_if<StorePath>(&target.target);
            if (!path) continue;
            const auto& update = updates->writes.at(index++);
            if (update && !updates->draft->apply({path->id, update->saved}))
                throw std::logic_error("storage preflight changed");
        }
    } else if (body.conditional()) updates = std::move(full);
    else updates = assign(body, writer, modern, store, static_cast<std::int32_t>(result.changed), budget.bytes);
    // A filtered path can select a different list after an earlier
    // assignment. Never expose a partial set of destinations on overflow.
    if (!updates) return finish(PlacementStatus::capacity);
    commit(std::move(*updates), status == PlacementStatus::placed);
    return finish(status);
}
} // namespace circuit::gameplay
