// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "wall_mount.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/sequence_hash.hpp>
#include <cmath>
#include <limits>

namespace circuit::gameplay::operation {
using namespace contracts;

namespace {
WallObject hung_at(const Entity& body, Vec3 to) {
    auto object = body.wall().object;
    object.cell = block_of(to);
    return object;
}
} // namespace

Vec3 rest_point(const Entity& body, Vec3 to) {
    return body.hanging() ? hung_at(body, to).center(body.kind == EntityKind::painting) : to;
}

// A contact with a portal stays: on both official servers a pig that is
// teleported right after touching one still goes through.
void relocate(RuleContext& ctx, EntityId id, Vec3 to) {
    if (const auto* hung = ctx.peek_entity(id); hung && hung->hanging()) {
        // It hangs in the block that holds the point, facing as before.
        detail::walls::removed(ctx, id); // off the map it shows
        const auto object = hung_at(*hung, to);
        to = rest_point(*hung, to);
        ctx.entity(id)->wall().object = object;
    }
    if (ctx.vehicle_of(id).value) detail::boats::leave_seat(ctx, id);
    // Seats lie up to four blocks from the vehicle and must stay in range.
    if (std::abs(to.y) > 4092.) detail::boats::removed(ctx, id);
    auto* body = ctx.entity(id);
    if (!body) return;
    const auto from = chunk_of(block_of(body->position)), next = chunk_of(block_of(to));
    if (from != next)
        ctx.record(TraceKind::entity_changed_chunk, block_of(to), id.value, pack_chunk(from), pack_chunk(next));
    ctx.relocate_entity(id, to);
    body = ctx.entity(id);
    body->fall_distance = 0;
    detail::boats::moved(ctx, id);
}

const Entity* find_body(RuleContext& ctx, const BoundActor& target) {
    if (!target.id.value) return nullptr;
    const auto* body = ctx.peek_entity(target.id);
    return body && body->uuid.high == target.high && body->uuid.low == target.low ? body : nullptr;
}

const PlayerInventory* find_user(RuleContext& ctx, const BoundActor& target) {
    if (target.id.value) return nullptr;
    const PlayerKey key{target.high, target.low};
    const auto* user = ctx.peek_player(key);
    return user && user->avatar && user->avatar->dimension == target.level && ctx.presence_of(key) ? user : nullptr;
}

namespace {
struct Dispatch {
    RuleContext& ctx;
    Scoreboard& scores;
    const Source& source;
    PlacementBudget& budget;
    Planned operator()(const EditTags& a) const { return edit_tags(ctx, a); }
    Planned operator()(const RandomAction& a) const { return random(ctx, a); }
    Planned operator()(const ScheduleFunction& a) const { return schedule(ctx, a, source); }
    Planned operator()(const ClearSchedule& a) const { return clear_schedule(ctx, a); }
    Planned operator()(const RunCommand& a) const { return run_command(ctx, a); }
    Planned operator()(const ClientLoading& a) const { return client_loading(ctx, a); }
    Planned operator()(const DifficultyLock& a) const { return lock_difficulty(ctx, a); }
    Planned operator()(const RideAction& a) const { return ride(ctx, a); }
    Planned operator()(const EnchantAction& a) const { return enchant(ctx, a); }
    Planned operator()(const CloneAction& a) const { return clone(ctx, a, budget); }
    Planned operator()(const FillBiome& a) const { return fill_biome(ctx, a, budget); }
    Planned operator()(const SpreadPlayers& a) const { return spread_players(ctx, a, scores, budget.search); }
    Planned operator()(const DamageAction& a) const { return damage(ctx, a); }
    Planned operator()(const SummonData& a) const { return summon(ctx, a); }
    Planned operator()(const SetActorItem& a) const { return replace_item(ctx, a); }
    Planned operator()(const EditEntity& a) const { return edit_entity(ctx, a); }
    Planned operator()(const MoveActors& a) const { return move(ctx, a); }
    Planned operator()(const SetAttribute& a) const { return set_attribute(ctx, a); }
    Planned operator()(const FillBlocks& a) const { return fill_blocks(ctx, a, budget); }
};
} // namespace

Planned plan(RuleContext& ctx, const WorldOperation& op, Scoreboard& scores, const Source& source,
             PlacementBudget& budget) {
    auto result = std::visit(Dispatch{ctx, scores, source, budget}, op);
    // The number of cells is known only here, unlike that of actors.
    if (result && result->work > budget.cells) return std::unexpected(PlacementStatus::capacity);
    return result;
}

Planned edit_tags(RuleContext& ctx, const EditTags& op) {
    struct Change {
        BoundActor target;
        EntityTags tags;
    };
    auto changes = std::make_shared<std::vector<Change>>();
    bool full{};
    for (const auto& target : op.targets) {
        const CommandActorLevel scope(ctx, target.level);
        const auto* body = find_body(ctx, target);
        const auto* user = body ? nullptr : find_user(ctx, target);
        if (!body && !user) return refused(OperationFault::missing);
        const auto& tags = body ? body->tags() : user->avatar->labels;
        const bool present = std::ranges::find(tags.values(), op.name) != tags.values().end();
        if (present != op.remove) continue;
        auto next = op.remove ? tags.without(op.name) : tags.with(op.name);
        if (!next) {
            full = true;
            continue;
        }
        changes->push_back({target, std::move(*next)});
    }
    if (changes->empty()) {
        auto plan = refused(full ? OperationFault::full : OperationFault::unchanged);
        plan.work = op.targets.size();
        return plan;
    }
    Plan plan{true, static_cast<std::int32_t>(changes->size()), {}, op.targets.size()};
    plan.apply = [&ctx, changes] {
        for (auto& change : *changes) {
            const CommandActorLevel scope(ctx, change.target.level);
            if (change.target.id.value) {
                (void)ctx.entity(change.target.id)->set_tags(std::move(change.tags));
            } else ctx.player({change.target.high, change.target.low}).avatar->labels = std::move(change.tags);
        }
    };
    return plan;
}

Planned random(RuleContext& ctx, const RandomAction& op) {
    using Kind = RandomAction::Kind;
    const auto names = ctx.sequences();
    if (!op.sequence.empty() || op.kind == Kind::reset_all)
        if (!names.streams) return std::unexpected(PlacementStatus::unavailable);
    Plan plan{true, 1};
    if (op.kind == Kind::reset_all) {
        plan.value = static_cast<std::int32_t>(names.streams->size());
        plan.apply = [names, seed = op.seed] {
            names.streams->clear();
            if (seed) *names.settings = {seed->salt, seed->world_seed, seed->sequence_id};
        };
        return plan;
    }
    if (op.kind == Kind::reset) {
        auto settings = *names.settings;
        if (op.seed) settings = {op.seed->salt, op.seed->world_seed, op.seed->sequence_id};
        plan.apply = [names, id = op.sequence, settings] {
            (*names.streams)[id] = RandomSequence::create(names.seed, sequence_id_hash(id), settings);
        };
        return plan;
    }
    // Both ends count. The command admits at most 2^31 - 1 values.
    const auto span = std::int64_t(op.last) - op.first + 1;
    const auto bound = static_cast<std::int32_t>(span);
    if (op.sequence.empty()) {
        auto preview = ctx.preview_level_random();
        plan.value = op.first + preview.next_int(bound);
        plan.apply = [&ctx, bound] { ctx.random_int(bound); };
        return plan;
    }
    const auto found = names.streams->find(op.sequence);
    auto stream = found != names.streams->end() ? found->second
                                                : RandomSequence::create(names.seed, sequence_id_hash(op.sequence), *names.settings);
    plan.value = op.first + stream.next_int(bound);
    plan.apply = [names, id = op.sequence, stream] { (*names.streams)[id] = stream; };
    return plan;
}

Planned schedule(RuleContext& ctx, const ScheduleFunction& op, const Source& source) {
    auto* pending = ctx.function_schedule();
    if (!pending) return std::unexpected(PlacementStatus::unavailable);
    if (!op.delay) return refused(OperationFault::same_tick);
    if (source.time < 0 || source.time > std::numeric_limits<std::int64_t>::max() - op.delay)
        return std::unexpected(PlacementStatus::unavailable);
    const FunctionSchedule::Entry entry{source.time + op.delay, op.tag, op.id};
    if (!pending->accepts(entry, op.append)) return refused(OperationFault::full);
    Plan plan{true, static_cast<std::int32_t>(entry.due % std::numeric_limits<std::int32_t>::max())};
    plan.reply.numbers = {static_cast<double>(entry.due)};
    plan.apply = [pending, entry, append = op.append] { (void)pending->add(entry, append); };
    return plan;
}

Planned run_command(RuleContext& ctx, const RunCommand& op) {
    auto* list = ctx.running_commands();
    if (!list) return std::unexpected(PlacementStatus::unavailable);
    if (list->size() >= max_running_commands) return refused(OperationFault::full);
    Plan plan{true, 1};
    plan.apply = [list, op] { list->push_back(op); };
    return plan;
}

Planned client_loading(RuleContext& ctx, const ClientLoading& op) {
    const auto* user = ctx.peek_player(op.player);
    if (!user || !user->avatar || !ctx.presence_of(op.player)) return refused(OperationFault::missing);
    if (user->avatar->loading == op.turns) return refused(OperationFault::unchanged);
    Plan plan{true, 1};
    plan.apply = [&ctx, op] { ctx.player(op.player).avatar->loading = op.turns; };
    return plan;
}

Planned lock_difficulty(RuleContext& ctx, const DifficultyLock& op) {
    auto* lock = ctx.difficulty_lock();
    if (!lock) return std::unexpected(PlacementStatus::unavailable);
    if (*lock == op.locked) return refused(OperationFault::unchanged);
    Plan plan{true, 1};
    plan.apply = [lock, locked = op.locked] { *lock = locked; };
    return plan;
}

Planned clear_schedule(RuleContext& ctx, const ClearSchedule& op) {
    auto* pending = ctx.function_schedule();
    if (!pending) return std::unexpected(PlacementStatus::unavailable);
    const auto count = pending->count(op.id, op.tag);
    if (!count) return refused(OperationFault::unchanged);
    Plan plan{true, static_cast<std::int32_t>(count)};
    plan.apply = [pending, id = op.id, tag = op.tag] { pending->remove(id, tag); };
    return plan;
}
} // namespace circuit::gameplay::operation
