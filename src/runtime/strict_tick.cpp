// SPDX-License-Identifier: AGPL-3.0-only
#include "strict_world.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/sky.hpp>

#ifdef CIRCUIT_BENCH_RESOURCES
#include "../../tools/bench/resources.hpp"
#endif

namespace circuit::runtime::detail {
using contracts::TraceKind;
using gameplay::ChunkLevel;

bool StrictLevel::runs(ChunkPos column, Tick now, bool entities) const {
    const auto* c = store.record(column);
    if (!c || c->level == ChunkLevel::unloaded || c->resumes > now) return false;
    return entities ? gameplay::entity_ticking(c->simulation) : gameplay::block_ticking(c->simulation);
}

void StrictWorld::commands(const std::vector<contracts::Command>& inputs) {
    auto weather = gameplay::weather_stream(seed, header.time);
    std::uint64_t index = 0;
    for (const auto& input : inputs) {
        enter(input.dimension);
        root(Phase::commands, index++);
        contracts::Result<void> result;
        const auto invalid = std::unexpected(contracts::ErrorCode::invalid_argument);
        const auto& body = input.body;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(input.dimension))) result = invalid;
        else if (auto* add = std::get_if<contracts::AddTicket>(&body))
            result = tickets.add(*add, dimension(), header.time, bundle().limits);
        else if (auto* remove = std::get_if<contracts::RemoveTicket>(&body)) result = tickets.remove(remove->ticket);
        else if (auto* p = std::get_if<contracts::PlayerPresence>(&body)) {
            if (p->held > 8) result = invalid;
            else {
                for (const auto& l : levels) l->players.erase(p->player);
                if (p->present) active().players[p->player] = {p->player, p->position, p->spectator, p->held};
            }
        } else if (std::holds_alternative<contracts::LevelsStarted>(body)) {
            header.started = now();
            gameplay::restart_weather(header.weather);
        } else if (auto* rule = std::get_if<contracts::SetGameRule>(&body)) {
            result = gameplay::check_game_rule(bundle(), *rule);
            if (result) gameplay::set_game_rule(bundle(), header.game_rules, *rule);
        } else if (auto* day = std::get_if<contracts::SetDayTime>(&body)) {
            if (day->time < 0) result = invalid;
            else header.day_time = day->time;
        } else if (auto* d = std::get_if<contracts::SetDifficulty>(&body)) {
            if (d->difficulty > contracts::max_difficulty) result = invalid;
            else header.difficulty = d->difficulty;
        } else if (auto* w = std::get_if<contracts::SetWeather>(&body)) {
            if (static_cast<std::uint8_t>(w->kind) >= contracts::weather_kind_count || w->duration < 0) result = invalid;
            else gameplay::set_weather(header.weather, *w, weather);
        } else {
            gameplay::apply_command(*this, input);
            continue;
        }
        record(result ? TraceKind::command_applied : TraceKind::command_rejected, {}, input.admission,
               result ? 0 : static_cast<std::uint64_t>(result.error()), 0);
    }
    gameplay::advance_weather(header.weather, game_rule("doWeatherCycle") != 0, weather);
    darken = gameplay::sky_darken(header.weather, header.day_time);
    if (game_rule("doDaylightCycle")) {
        if (header.day_time == INT64_MAX) throw std::overflow_error("strict: day time exhausted");
        ++header.day_time;
    }
}

void StrictWorld::scheduled(TickList list) {
    auto& lv = active();
    std::vector<gameplay::ScheduledTick> due;
    for (auto c : lv.loaded) {
        auto* data = lv.store.payload(c);
        if (!data || data->ticks.empty() || !lv.runs(c, header.time)) continue;
        std::erase_if(data->ticks, [&](const auto& entry) {
            if (entry.list != list || entry.tick.due > header.time) return false;
            due.push_back(entry.tick);
            return true;
        });
    }
    std::ranges::sort(due, gameplay::tick_before);
    const auto count = std::min<std::size_t>(due.size(), bundle().limits.max_scheduled_ticks_per_list);
    for (auto i = count; i < due.size(); ++i)
        lv.store.ensure_payload(chunk_of(due[i].pos)).ticks.push_back({list, due[i]});
    due.resize(count);

    // Drain all roots before running the first. Only waiting block roots
    // with rules remain visible. A new pending tick has its own lifetime.
    for (const auto& t : due) {
        lv.scheduled.erase({list, t.pos, t.block});
        if (list == TickList::block && t.block != BlockType::other) lv.drained.emplace(t.pos, t.block);
    }
    std::uint64_t index = 0;
    for (const auto& t : due) {
        if (list == TickList::block) lv.drained.erase({t.pos, t.block});
        root(list == TickList::block ? Phase::block_ticks : Phase::fluid_ticks, index++);
        gameplay::run_scheduled_tick(*this, list, t);
    }
}

void StrictWorld::chunks() {
    root(Phase::chunks, 0);
    auto& lv = active();
    tickets.expire(header.time, dimension());
    const auto desired = tickets.levels(dimension());
    // Merge the two sorted streams. Changes, removals and arrivals must
    // interleave in coordinate order even when a ticket moves in one tick.
    std::vector<ChunkPos> next;
    next.reserve(desired.size());
    auto old = lv.loaded.begin();
    auto target = desired.begin();
    while (old != lv.loaded.end() || target != desired.end()) {
        if (target == desired.end() || (old != lv.loaded.end() && *old < target->first.pos)) {
            const auto pos = *old++;
            record(TraceKind::chunk_unloaded, chunk_origin(pos), lv.store.record(pos)->generation, 0, 0);
            if (const auto* data = lv.store.payload(pos)) {
                std::vector<const Entity*> leaving;
                for (const auto& e : data->entities)
                    if (!e->returns) leaving.push_back(e.get());
                std::ranges::sort(leaving, {}, &Entity::id);
                for (auto* e : leaving)
                    record(TraceKind::entity_removed, block_of(e->position), e->id.value,
                           static_cast<std::uint64_t>(gameplay::RemovalReason::unloaded), 0);
            }
            lv.store.set_levels(pos, {}, header.time, [this] { drop_cursor(); });
            lv.light_changed = true;
            continue;
        }
        const auto pos = target->first.pos;
        const auto levels = target->second;
        const auto status = gameplay::status_of(levels.load);
        const bool known = old != lv.loaded.end() && *old == pos;
        const auto before = known ? lv.store.record(pos)->level : ChunkLevel::unloaded;
        lv.store.set_levels(pos, levels, header.time, [this] { drop_cursor(); });
        if (!known) {
            lv.light_changed = true;
            record(TraceKind::chunk_loaded, chunk_origin(pos), lv.store.record(pos)->generation, static_cast<unsigned>(status), 0);
        } else {
            ++old;
            if (before != status)
                record(TraceKind::chunk_level_changed, chunk_origin(pos), static_cast<unsigned>(before), static_cast<unsigned>(status), 0);
        }
        next.push_back(pos);
        ++target;
    }
    lv.loaded = std::move(next);
    lv.store.return_entities(header.time, header.next_entity_id, [&](EntityId prior, const Entity& e) {
        auto node = lv.by_id.extract(prior);
        node.key() = e.id;
        lv.by_id.insert(std::move(node));
        const auto cell = block_of(e.position);
        record(TraceKind::entity_loaded, cell, e.id.value, prior.value, gameplay::entity_payload(e));
        const auto vec = [&](TraceKind kind, contracts::Vec3 v) {
            record(kind, cell, contracts::double_bits(v.x), contracts::double_bits(v.y), contracts::double_bits(v.z));
        };
        vec(TraceKind::entity_spawn_position, e.position);
        vec(TraceKind::entity_spawn_velocity, e.velocity);
    });
}

void StrictWorld::random_ticks() {
    if (game_rule("randomTickSpeed") <= 0) return;
    auto& lv = active();
    std::vector<ChunkPos> selected;
    for (auto pos : lv.loaded) {
        const auto sim = lv.store.record(pos)->simulation;
        if (gameplay::random_ticks_run(bundle().rules->random_ticks, sim, pos, lv.players)) selected.push_back(pos);
    }
    std::uint64_t index = 0;
    for (const auto pos : gameplay::random_tick_order(std::move(selected))) {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), pos}, r->random_columns);
#endif
        root(Phase::random_ticks, index++);
        gameplay::run_random_ticks(*this, pos, world().sections());
    }
}

void StrictWorld::block_events() {
    auto& lv = active();
    std::deque<BlockEvent> waiting;
    std::uint64_t index = 0;
    while (!lv.events.empty()) {
        const auto event = lv.events.front();
        lv.events.pop_front();
        const auto* c = lv.store.record(chunk_of(event.pos));
        if (!c || !gameplay::block_ticking(c->simulation)) {
            waiting.push_back(event);
            continue;
        }
        if (index >= bundle().limits.max_block_events_per_tick) throw std::runtime_error("strict: block event capacity exceeded");
        lv.queued.erase(event);
        root(Phase::block_events, index++);
        gameplay::run_block_event(*this, event);
    }
    lv.events.swap(waiting);
}

void StrictWorld::tick_entities() {
    auto& lv = active();
    std::vector<EntityId> order;
    for (const auto& [id, e] : lv.by_id)
        if (!e->returns && lv.runs(chunk_of(block_of(e->position)), header.time, true)) order.push_back(id);
    std::ranges::sort(order);
    for (const auto id : order) {
        root(Phase::entities, id.value);
        gameplay::run_entity(*this, id);
    }
}

void StrictWorld::tick_block_entities() {
    auto& lv = active();
    std::vector<std::pair<std::uint64_t, BlockPos>> order;
    for (auto c : lv.loaded) {
        auto* data = lv.store.payload(c);
        if (!data || !lv.runs(c, header.time)) continue;
        for (const auto& [pos, be] : data->block_entities) order.emplace_back(be->order, pos);
    }
    std::ranges::sort(order);
    for (const auto& [index, pos] : order) {
        root(Phase::block_entities, index);
        gameplay::run_block_entity(*this, pos);
    }
}

void StrictWorld::advance(const std::vector<contracts::Command>& inputs) {
    if (failed) throw std::logic_error("strict: previous tick failed");
    failed = true;
    if (header.time == UINT64_MAX) throw std::overflow_error("strict: time exhausted");
    ++header.time;
    previous = std::move(current);
    for (std::size_t i = 0; i < levels.size(); ++i)
        if (std::exchange(levels[i]->light_changed, false)) lights[i].reset();
    records.clear();
    commands(inputs);
    for (auto id : contracts::level_order) {
        enter(id);
        scheduled(TickList::block);
        scheduled(TickList::fluid);
        chunks();
        auto& lv = active();
        if (lv.loaded.empty()) continue;
        const bool busy = !lv.players.empty() || tickets.keeps_active(id);
        if (busy) lv.last_active = header.time;
        random_ticks();
        block_events();
        if (gameplay::level_awake(busy, header.time, lv.last_active, header.started)) {
            tick_entities();
            tick_block_entities();
        }
    }
    if (!maps.empty()) {
        root(Phase::commands, 0);
        gameplay::forget_map_holders(*this);
        for (auto id : contracts::level_order)
            if (!level(id).players.empty()) {
                enter(id);
                gameplay::explore_held_maps(*this);
            }
    }
    current = snapshot();
    failed = false;
}

} // namespace circuit::runtime::detail
