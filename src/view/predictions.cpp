// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <deque>
#include <map>

namespace circuit::view {

// Corrections name the clicked cell and its neighbour. If an interaction
// actually changes the clicked cell, track the writes to this pair by
// command root. The change feed intentionally omits restored cells.
Sessions::InteractionUpdates Sessions::interaction_updates(const runtime::Engine& engine) const {
    using namespace contracts;
    constexpr auto level = DimensionId::overworld;
    if (!avatars() || config_.chunk_projection != ChunkProjection::current) return {};

    struct History {
        const TraceRecord* first{};
        const TraceRecord* last{};
        const Action* source{};
    };
    std::map<BlockPos, History> history;
    for (const auto& [_, a] : actions_) {
        if (!a.use_on || a.correct.size() != 2) continue;
        for (auto pos : a.correct) history.try_emplace(pos);
    }
    if (history.empty()) return {};

    const Action* action{};
    const TraceRecord* verdict{};
    for (const auto& event : engine.events()) {
        if (event.dimension != level) continue;
        if (event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) {
            action = nullptr;
            if (event.kind == TraceKind::command_applied && event.key.phase == Phase::commands) {
                const auto it = actions_.find(event.a);
                if (it != actions_.end() && it->second.use_on && it->second.correct.size() == 2) {
                    action = &it->second;
                    verdict = &event;
                }
            }
            continue;
        }
        if (event.kind != TraceKind::block_changed || event.a == event.b) continue;
        if (action && (event.key.phase != Phase::commands || event.key.tick != verdict->key.tick ||
                       event.key.level != verdict->key.level || event.key.root != verdict->key.root))
            action = nullptr;
        // Larger transitions such as portals have their own grouping.
        if (action && event.pos != action->correct[0] && event.pos != action->correct[1]) {
            history.erase(action->correct[0]);
            history.erase(action->correct[1]);
            action = nullptr;
        }
        const auto found = history.find(event.pos);
        if (found == history.end()) continue;
        auto& h = found->second;
        // An earlier placement, later command or scheduled update must
        // retain its own delivery order, even if it writes the same value.
        if (!action || (h.source && (h.source->correct.front() != action->correct.front() || h.last->b != event.a))) {
            history.erase(found);
            if (history.empty()) return {};
            continue;
        }
        if (!h.first) {
            h.first = &event;
            h.source = action;
        }
        h.last = &event;
    }

    InteractionUpdates updates;
    const auto committed = [&](const History& h) -> std::optional<runtime::ChangeFeed::Block> {
        if (h.first->a == h.last->b && h.first->key.root == h.last->key.root) return {};
        const auto pos = h.first->pos;
        const auto state = engine.block(level, pos);
        if (!state || state->raw() != h.last->b) return {};
        return runtime::ChangeFeed::Block{level, pos, *state};
    };
    const bool bulk = engine.changes().blocks.size() >= 16 * 16 * 16;
    for (const auto& [pos, h] : history) {
        if (!h.first || h.source->correct.front() != pos) continue;
        const auto adjacent = h.source->correct.back();
        const auto it = history.find(adjacent);
        const auto* beside = it == history.end() ? nullptr : &it->second;
        const bool pair = !bulk && chunk_of(pos) == chunk_of(adjacent) && (pos.y >> 4) == (adjacent.y >> 4) &&
                          beside && beside->source == h.source;
        const bool restored = h.first->a == h.last->b;
        if (!pair && !restored) continue;
        const auto target = committed(h);
        if (!target) continue;
        const auto neighbor = pair ? committed(*beside) : std::nullopt;
        if (!neighbor && !restored) continue;
        const auto root = h.first->key.root;
        const bool first = !neighbor || h.first->key.seq < beside->first->key.seq;
        updates.emplace(pos, InteractionUpdate{*target, root, first});
        if (neighbor) updates.emplace(adjacent, InteractionUpdate{*neighbor, root, !first});
    }
    return updates;
}

void Sessions::predictions(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& batch,
                           InteractionUpdates& interactions) {
    using namespace contracts;
    constexpr auto level = DimensionId::overworld;
    if (published_ == engine.time() ||
        std::ranges::none_of(actions_, [](const auto& a) { return a.second.use_on; })) return;

    // Use-on replies describe the two cells after the command. The ordinary
    // column update still reports the tick's final state to all observers.
    struct Reply {
        net::ConnId id;
        std::uint64_t root;
        BlockPos pos;
        gameplay::BlockState state, final;
    };
    std::deque<Reply> replies;
    std::map<BlockPos, gameplay::BlockState> later;
    const auto& events = engine.events();
    for (const auto& e : events) {
        if (e.key.phase != Phase::commands) break;
        if (e.dimension != level || (e.kind != TraceKind::command_applied && e.kind != TraceKind::command_rejected)) continue;
        const auto it = actions_.find(e.a);
        if (it == actions_.end() || !it->second.use_on) continue;
        const auto& a = it->second;
        if (!find(a.id)) continue;
        for (auto pos : a.correct) {
            const ChunkKey column{level, chunk_of(pos)};
            if (!gameplay::in_world(bundle_, pos) || !view_.columns().watching(a.id, column)) continue;
            // A newly delivered column already contains the final state.
            if (auto sent = batch.delivered.find(column);
                sent != batch.delivered.end() && sent->second.contains(a.id)) continue;
            auto cell = later.find(pos);
            if (cell == later.end()) {
                const auto state = engine.block(level, pos);
                if (!state) continue;
                cell = later.emplace(pos, *state).first;
            }
            replies.push_back({a.id, e.key.root, pos, cell->second, cell->second});
        }
    }

    interactions = interaction_updates(engine);

    // Undo later writes only at the requested cells. Multiple clicks on one
    // position can each see a different state even if the net change is zero.
    auto i = events.size();
    for (auto it = replies.rbegin(); it != replies.rend(); ++it) {
        while (i) {
            const auto& e = events[i - 1];
            if (e.key.phase == Phase::commands && e.key.root <= it->root) break;
            --i;
            if (e.kind != TraceKind::block_changed || e.dimension != level) continue;
            if (auto cell = later.find(e.pos); cell != later.end())
                cell->second = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a)).value();
        }
        it->state = later.at(it->pos);
    }

    // Resuming a frozen world can settle many input batches at once. Keep
    // this burst separate from other staged traffic without changing the
    // ordinary service-loop flush or the network's per-connection budget.
    constexpr std::size_t batch_size = 4096;
    const bool split = replies.size() >= batch_size;
    if (split) out.flush();
    std::size_t staged{};
    const auto send = [&](net::ConnId id, BlockPos pos, gameplay::BlockState state) {
        if (staged == batch_size) {
            out.flush();
            staged = 0;
        }
        out.send(id, wire_.block_update({pos.x, pos.y, pos.z}, palette().wire(state)));
        ++staged;
    };

    // A later command can restore the initial state. Only send a private
    // repair if neither the change feed nor a shared interaction covers it.
    std::map<std::pair<net::ConnId, BlockPos>, gameplay::BlockState> restore;
    const auto& changes = engine.changes().blocks;
    for (const auto& r : replies) {
        send(r.id, r.pos, r.state);
        const auto key = std::pair{r.id, r.pos};
        if (r.state == r.final) restore.erase(key);
        else if (!interactions.contains(r.pos) && !std::ranges::binary_search(changes, std::pair{level, r.pos}, {},
                     [](const auto& b) { return std::pair{b.level, b.pos}; }))
            restore.insert_or_assign(key, r.final);
    }
    for (const auto& [key, state] : restore) send(key.first, key.second, state);
    if (split) out.flush();
}

} // namespace circuit::view
