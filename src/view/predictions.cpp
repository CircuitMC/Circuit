// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "ignition.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <set>
#include <vector>

namespace circuit::view {

namespace {
std::string_view registered_name(std::uint64_t raw) {
    if ((raw & 255) != static_cast<unsigned>(gameplay::BlockType::other)) return {};
    const auto block = gameplay::registry::block_of(static_cast<std::uint32_t>(raw >> 8));
    return block ? gameplay::registry::block(*block).name : std::string_view{};
}

// Global sounds are heard by each player at most 32 blocks away. The
// source is the center of the block. Quantize only the final position.
contracts::BlockPos sound_origin(contracts::BlockPos p, contracts::Vec3 feet) {
    const double dx = p.x + 0.5 - feet.x, dy = p.y + 0.5 - feet.y, dz = p.z + 0.5 - feet.z;
    const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (distance <= 32.0) return p;
    const auto scale = 32.0 / distance;
    return contracts::block_of({feet.x + dx * scale, feet.y + dy * scale, feet.z + dz * scale});
}

// Keep the portal and its own support together. Defer looking for support
// changes until a portal or a disappearing fire is actually observed.
struct Root {
    std::size_t start{};
    std::set<ignition::Position> marked, rim;
    struct Previous {
        std::uint64_t state;
        bool cleared{};
    };
    std::map<ignition::Position, Previous> replaced;
    std::optional<contracts::DimensionId> eye;

    void effect(const contracts::TraceRecord& e) {
        if (e.a == 1503) {
            marked.emplace(e.dimension, e.pos);
            eye = e.dimension;
        } else if (eye == e.dimension && e.a == 2001 && registered_name(e.b) == "end_portal") {
            replaced.try_emplace({e.dimension, e.pos}, e.b);
        }
    }

    void mark(const contracts::TraceRecord& e) {
        const auto before = registered_name(e.a);
        if (before == "nether_portal") {
            marked.emplace(e.dimension, e.pos);
            for (const auto d : contracts::all_directions) rim.emplace(e.dimension, e.pos.relative(d));
        } else if (registered_name(e.b) == "nether_portal" ||
                   (eye == e.dimension && registered_name(e.b) == "end_portal")) marked.emplace(e.dimension, e.pos);
        else if (before == "fire" && e.b == gameplay::blocks::air().raw()) {
            marked.emplace(e.dimension, e.pos);
            marked.emplace(e.dimension, e.pos.relative(contracts::Direction::down));
        }
    }
    void finish(std::span<const contracts::TraceRecord> events, ignition::Groups& groups) {
        if (marked.empty()) return;
        for (const auto& w : events.subspan(start)) {
            if (w.kind != contracts::TraceKind::block_changed) continue;
            const ignition::Position at{w.dimension, w.pos};
            if (marked.contains(at) || (w.a == gameplay::blocks::obsidian().raw() && rim.contains(at))) {
                auto [it, added] = groups.writes.try_emplace(at, start, w.b, w.key.seq, false);
                if (!added) it->second.state = w.b;
                it->second.opening = registered_name(w.b) == "nether_portal";
                if (auto old = replaced.find(at); old != replaced.end()) {
                    const auto air = gameplay::blocks::air().raw();
                    auto& [state, cleared] = old->second;
                    it->second.reopened = cleared && w.a == air && w.b == state;
                    cleared = w.a == state && w.b == air;
                }
            }
        }
        marked.clear();
        rim.clear();
        replaced.clear();
        eye.reset();
    }
};
} // namespace

// Corrections name the clicked cell and its neighbour. If an interaction
// actually changes the clicked cell, track the writes to this pair by
// command root. The change feed intentionally omits restored cells.
Sessions::InteractionUpdates Sessions::interaction_updates(
        const runtime::Engine& engine, const ignition::Groups& groups) const {
    using namespace contracts;
    if (!avatars() || config_.chunk_projection != ChunkProjection::current) return {};

    struct History {
        const TraceRecord* first{};
        const TraceRecord* last{};
        const Action* source{};
    };
    // All command records sort before the dimension ticks, including
    // commands issued outside the overworld. Only their verdict knows the
    // original world if a player has since transferred or disconnected.
    std::map<ignition::Position, History> history;
    for (const auto& e : engine.events()) {
        if (e.key.phase != Phase::commands) break;
        if (e.kind != TraceKind::command_applied || !projects(e.dimension)) continue;
        const auto it = actions_.find(e.a);
        if (it == actions_.end() || !it->second.use_on || it->second.correct.size() != 2) continue;
        for (auto pos : it->second.correct) {
            const ignition::Position at{e.dimension, pos};
            if (!groups.writes.contains(at)) history.try_emplace(at);
        }
    }
    if (history.empty()) return {};

    const Action* action{};
    const TraceRecord* verdict{};
    for (const auto& event : engine.events()) {
        if (!projects(event.dimension)) continue;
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
        if (action && (event.dimension != verdict->dimension || event.key.phase != Phase::commands ||
                       event.key.tick != verdict->key.tick ||
                       event.key.level != verdict->key.level || event.key.root != verdict->key.root))
            action = nullptr;
        // Larger transitions such as portals have their own grouping.
        if (action && event.pos != action->correct[0] && event.pos != action->correct[1]) {
            history.erase({event.dimension, action->correct[0]});
            history.erase({event.dimension, action->correct[1]});
            action = nullptr;
        }
        const auto found = history.find({event.dimension, event.pos});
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
        const auto level = h.first->dimension;
        const auto state = engine.block(level, pos);
        if (!state || state->raw() != h.last->b) return {};
        return runtime::ChangeFeed::Block{level, pos, *state};
    };
    const bool bulk = engine.changes().blocks.size() >= 16 * 16 * 16;
    for (const auto& [at, h] : history) {
        const auto& [level, pos] = at;
        if (!h.first || h.source->correct.front() != pos) continue;
        const auto adjacent = h.source->correct.back();
        const auto it = history.find({level, adjacent});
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
        updates.emplace(at, InteractionUpdate{*target, root, first});
        if (neighbor) updates.emplace(ignition::Position{level, adjacent}, InteractionUpdate{*neighbor, root, !first});
    }
    return updates;
}

void Sessions::predictions(const runtime::Engine& engine, net::Outbox& out, const ChunkWatchers::Changes& batch,
                           InteractionUpdates& interactions, ignition::Groups& groups) {
    using namespace contracts;
    if (published_ == engine.time()) return;
    const auto& events = engine.events();
    const bool current = avatars() && config_.chunk_projection == ChunkProjection::current;
    const bool has_use = std::ranges::any_of(actions_, [](const auto& a) { return a.second.use_on; });
    if (!current && !has_use) return;

    // Use-on replies describe the two cells after the command. The ordinary
    // column update still reports the tick's final state to all observers.
    struct Reply {
        net::ConnId id;
        std::uint64_t root;
        ignition::Position at;
        gameplay::BlockState state, final;
    };
    struct Effect {
        const TraceRecord* event;
        std::optional<net::ConnId> broken;
    };
    std::vector<Effect> effects;
    std::vector<Reply> replies;
    std::map<ignition::Position, gameplay::BlockState> later;
    const auto& changes = engine.changes().blocks;
    const bool small = current && changes.size() < 16 * 16 * 16;
    const bool group = small && changes.size() > 1;
    Root writes;
    std::optional<net::ConnId> actor;
    std::optional<PlayerKey> flint;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        const auto& previous = events[writes.start].key;
        if (e.key.phase != previous.phase || e.key.root != previous.root || e.key.level != previous.level) {
            writes.finish(std::span{events}.first(i), groups);
            writes.start = i;
            actor.reset();
            flint.reset();
        }
        const auto level = e.dimension;
        if (!projects(level)) continue;
        if (e.kind == TraceKind::block_changed) {
            // Later writes own the final state even if the cell is restored.
            if (!groups.writes.empty()) groups.writes.erase({level, e.pos});
            if ((group || writes.eye) && e.key.phase == Phase::commands) writes.mark(e);
            continue;
        }
        if (current && ignition::level_effect(e)) {
            if (small && e.key.phase == Phase::commands) writes.effect(e);
            effects.push_back({&e, {}});
            continue;
        }
        if (e.key.phase != Phase::commands) continue;
        if (current && ignition::sound(e)) {
            effects.push_back({&e, {}});
            if (actor && static_cast<SoundEvent>(e.a & 255) == SoundEvent::flint_and_steel_use &&
                PlayerKey{e.b, e.c} == players_.at(*actor).key())
                flint = PlayerKey{e.b, e.c};
            continue;
        }
        if (flint && actor && e.kind == TraceKind::player_slot_changed && *flint == PlayerKey{e.a, e.b} &&
            (e.c >> 48) >= hotbar_first && (e.c >> 48) <= offhand_slot &&
            (e.c & ((std::uint64_t{1} << 48) - 1)) == pack_stack({})) {
            effects.push_back({&e, actor});
            flint.reset();
            continue;
        }
        if (!has_use || (e.kind != TraceKind::command_applied && e.kind != TraceKind::command_rejected)) continue;
        const auto it = actions_.find(e.a);
        if (it == actions_.end() || !it->second.use_on) continue;
        const auto& a = it->second;
        if (const auto* p = find(a.id); !p || p->dimension != level) continue;
        if (e.kind == TraceKind::command_applied) actor = a.id;
        for (auto pos : a.correct) {
            const ChunkKey column{level, chunk_of(pos)};
            if (!gameplay::in_world(bundle_.shape(level), pos) || !view_.columns().watching(a.id, column)) continue;
            // A newly delivered column already contains the final state.
            if (auto sent = batch.delivered.find(column);
                sent != batch.delivered.end() && sent->second.contains(a.id)) continue;
            const ignition::Position at{level, pos};
            auto cell = later.find(at);
            if (cell == later.end()) {
                const auto state = engine.block(level, pos);
                if (!state) continue;
                cell = later.emplace(at, *state).first;
            }
            replies.push_back({a.id, e.key.root, at, cell->second, cell->second});
        }
    }

    writes.finish(events, groups);
    if (has_use) interactions = interaction_updates(engine, groups);
    if (replies.empty() && effects.empty()) return;

    // Undo later writes only at the requested cells. Multiple clicks on one
    // position can each see a different state even if the net change is zero.
    auto i = events.size();
    for (auto it = replies.rbegin(); it != replies.rend(); ++it) {
        while (i) {
            const auto& e = events[i - 1];
            if (e.key.phase == Phase::commands && e.key.root <= it->root) break;
            --i;
            if (e.kind != TraceKind::block_changed) continue;
            if (auto cell = later.find({e.dimension, e.pos}); cell != later.end())
                cell->second = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a)).value();
        }
        it->state = later.at(it->at);
    }

    // Resuming a frozen world can settle many input batches at once. Keep
    // this burst separate from other staged traffic without changing the
    // ordinary service-loop flush or the network's per-connection budget.
    constexpr std::size_t batch_size = 4096;
    const bool split = replies.size() + effects.size() >= batch_size;
    if (split) out.flush();
    std::size_t staged{};
    const auto reserve = [&] {
        if (staged == batch_size) {
            out.flush();
            staged = 0;
        }
        ++staged;
    };
    const auto send = [&](net::ConnId id, BlockPos pos, gameplay::BlockState state) {
        reserve();
        out.send(id, wire_.block_update({pos.x, pos.y, pos.z}, palette().wire(state)));
    };

    // Place the effects of each real action before its own corrections.
    // The ordinary event loop still visits every command verdict once.
    std::size_t cursor{};
    const auto through = [&](std::optional<std::uint64_t> root) {
        for (; cursor < effects.size(); ++cursor) {
            const auto& effect = effects[cursor];
            const auto& e = *effect.event;
            if (root && (e.key.phase != Phase::commands || e.key.root > *root)) break;
            const auto p = e.pos;
            const Vec3 center{p.x + 0.5, p.y + 0.5, p.z + 0.5};
            if (e.kind == TraceKind::level_event) {
                const auto event = static_cast<int>(e.a);
                const auto data = event == 2001 ? ignition::destroyed(palette(), e.b) : static_cast<int>(e.b);
                if (e.c == 1) {
                    for (const auto& [id, player] : players_) {
                        const auto at = sound_origin(p, player.position);
                        reserve();
                        out.send(id, wire_.level_event(event, {at.x, at.y, at.z}, data, true));
                    }
                } else {
                    const auto ids = nearby({double(p.x), double(p.y), double(p.z)}, 64, e.dimension);
                    if (ids.empty()) continue;
                    reserve();
                    out.send(ids, out.share(wire_.level_event(event, {p.x, p.y, p.z}, data)));
                }
            } else if (e.kind == TraceKind::sound_played) {
                const auto value = static_cast<std::int64_t>(sound_seed_++);
                const auto sound = static_cast<SoundEvent>(e.a & 255);
                const auto bits = static_cast<std::uint32_t>(e.a >> 32);
                auto ids = nearby(center, 16, e.dimension);
                if (sound == SoundEvent::flint_and_steel_use) {
                    if (const auto it = online_.find({e.b, e.c}); it != online_.end()) std::erase(ids, it->second);
                }
                if (ids.empty()) continue;
                reserve();
                out.send(ids, out.share(wire_.sound(sound, p, bits ? std::bit_cast<float>(bits) : 1.0f, value)));
            } else if (effect.broken) {
                const auto owner = *effect.broken;
                const auto status = (e.c >> 48) == offhand_slot ? 48 : 47;
                const auto packet = wire_.entity_event(players_.at(owner).number, status);
                reserve();
                out.send(owner, packet);
                if (const auto seen = followers_.find(owner); seen != followers_.end())
                    for (auto id : seen->second) {
                        reserve();
                        out.send(id, packet);
                    }
            }
        }
    };

    // A later command can restore the initial state. Only send a private
    // repair if neither the change feed nor a shared interaction covers it.
    std::map<std::pair<net::ConnId, BlockPos>, gameplay::BlockState> restore;
    for (const auto& r : replies) {
        through(r.root);
        send(r.id, r.at.second, r.state);
        const auto key = std::pair{r.id, r.at.second};
        if (r.state == r.final) restore.erase(key);
        else if (!interactions.contains(r.at) && !std::ranges::binary_search(changes, r.at, {},
                     [](const auto& b) { return std::pair{b.level, b.pos}; }))
            restore.insert_or_assign(key, r.final);
    }
    through(std::nullopt);
    for (const auto& [key, state] : restore) send(key.first, key.second, state);
    if (split) out.flush();
}

} // namespace circuit::view
