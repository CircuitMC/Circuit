// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <deque>
#include <map>

namespace circuit::view {

void Sessions::predictions(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& batch) {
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

    // A later command can also restore the initial state. In that case
    // there is no shared block delta to undo the last private reply.
    std::map<std::pair<net::ConnId, BlockPos>, gameplay::BlockState> restore;
    const auto& changes = engine.changes().blocks;
    for (const auto& r : replies) {
        send(r.id, r.pos, r.state);
        const auto key = std::pair{r.id, r.pos};
        if (r.state == r.final) restore.erase(key);
        else if (!std::ranges::binary_search(changes, std::pair{level, r.pos}, {},
                     [](const auto& b) { return std::pair{b.level, b.pos}; }))
            restore.insert_or_assign(key, r.final);
    }
    for (const auto& [key, state] : restore) send(key.first, key.second, state);
    if (split) out.flush();
}

} // namespace circuit::view
