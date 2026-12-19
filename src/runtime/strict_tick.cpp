// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/avatars.hpp>
#include "../gameplay/entity_turn.hpp"
#include "../gameplay/arrow_clock.hpp"
#include "../gameplay/passive_spawn.hpp"
#include "strict_world.hpp"
#include "../gameplay/column_access.hpp"
#include "../gameplay/item_travel.hpp"
#include "../gameplay/player_travel.hpp"
#include "../gameplay/player_spawn.hpp"
#include "../gameplay/pearl_resume.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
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

void StrictLevel::update_activity(ChunkPos pos) {
    const auto* record = store.record(pos);
    const auto* data = store.payload(pos);
    const auto update = [pos](auto& columns, bool present) {
        if (present) columns.insert(pos);
        else columns.erase(pos);
    };
    update(entity_columns, data && gameplay::entity_ticking(record->simulation) && !data->entities.empty());
    update(block_entity_columns, data && gameplay::block_ticking(record->simulation) && !data->block_entities.empty());
}

void StrictWorld::suspend_pearls(PlayerKey key) {
    const auto* inv = peek_player(key);
    if (!inv || !inv->avatar) return;
    const auto origin = dimension();
    const bool vanish = inv->avatar->living.dead && game_rule("enderPearlsVanishOnDeath");
    std::vector<std::pair<EntityId, DimensionId>> owned;
    for (const auto host : contracts::level_order) {
        const auto& lv = level(host);
        for (const auto id : lv.pearls) {
            const auto& flight = lv.by_id.at(id)->ender_pearl();
            if (flight.thrown->owner == key) owned.emplace_back(id, host);
        }
    }
    // Match the order in which projectiles began their current flights,
    // regardless of the order in which the dimensions are visited.
    std::ranges::sort(owned);
    for (const auto& [id, host] : owned) {
        enter(host);
        const auto& e = *active().by_id.at(id);
        if (!vanish) player(key).pearls.push_back(gameplay::SavedPearl::save(e, host));
        if (active().find(id)) {
            const auto reason = vanish ? gameplay::RemovalReason::despawned : gameplay::RemovalReason::unloaded;
            record(TraceKind::entity_removed, block_of(e.position), id.value, static_cast<std::uint64_t>(reason), 0);
        }
        detach_entity(id, vanish);
    }
    enter(origin);
}

void StrictWorld::commands(const std::vector<contracts::Command>& inputs, const ChangeFeed& changes) {
    if (failed) throw std::logic_error("strict: previous tick failed");
    if (!gameplay::executable_inputs(inputs, bundle().rules->id, bundle().id))
        throw std::invalid_argument("strict: unsupported command");
    failed = true;
    if (!pending) begin_tick(changes);
    auto& [weather, ignitions, poses, hands, index, pearl_returns] = *pending;
    for (const auto& input : inputs) {
        enter(input.dimension);
        root(Phase::commands, index++);
        contracts::Result<void> result;
        const auto invalid = std::unexpected(contracts::ErrorCode::invalid_argument);
        const auto& body = input.body;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(input.dimension))) result = invalid;
        else if (identities && !identities->admit(body)) result = std::unexpected(contracts::ErrorCode::occupied);
        else if (auto* add = std::get_if<contracts::AddTicket>(&body)) {
            result = tickets.add(*add, dimension(), header.time, bundle().limits);
            if (result) active().tickets_changed = true;
        } else if (auto* remove = std::get_if<contracts::RemoveTicket>(&body)) {
            // IDs are global. The command can remove a different level's ticket.
            result = tickets.remove(remove->ticket);
            if (result) {
                // A ticket added in this batch already marked its own level.
                const auto prior = std::ranges::lower_bound(previous.tickets, remove->ticket, {}, &gameplay::Ticket::id);
                if (prior != previous.tickets.end() && prior->id == remove->ticket)
                    level(prior->dimension).tickets_changed = true;
            }
        } else if (const auto* a = std::get_if<contracts::PlayerAttack>(&body)) {
            const auto dead = gameplay::apply_attack(*this, *a, input.admission, ignitions, hands);
            if (!dead) result = std::unexpected(dead.error());
            else if (!dead->empty()) {
                for (const auto& key : *dead) active().players.erase(key);
                active().random_order.reset();
            }
        } else if (const auto* strike = std::get_if<contracts::PlayerAttackAnimal>(&body)) {
            result = gameplay::apply_attack_animal(*this, *strike, input.admission, hands, poses);
        } else if (gameplay::avatar_input(body)) {
            const auto check = gameplay::detail::check_pearl_return(*this, body, header.next_entity_id);
            const auto p = check ? gameplay::apply_avatar(*this, body, poses, hands) :
                                   contracts::Result<contracts::PlayerPresence>(std::unexpected(check.error()));
            if (!p) result = std::unexpected(p.error());
            else {
                if (!p->present && std::holds_alternative<contracts::PlayerPresence>(body)) {
                    pearl_returns.erase(p->player);
                    suspend_pearls(p->player);
                } else if (p->present) {
                    if (const auto* inv = peek_player(p->player); inv && !inv->pearls.empty()) pearl_returns.insert(p->player);
                }
                auto destination = dimension();
                if (std::holds_alternative<contracts::PlayerRespawn>(body)) {
                    ignitions.erase(p->player);
                    destination = peek_player(p->player)->avatar->dimension;
                }
                const bool nearby = bundle().rules->random_ticks == contracts::RandomTickRange::block_ticking_near_player;
                for (auto& lv : levels) {
                    if (p->present && lv.get() == &level(destination)) {
                        const auto [at, added] = lv->players.try_emplace(p->player);
                        const auto& old = at->second;
                        if (nearby && (added || old.spectator != p->spectator ||
                            old.position.x != p->position.x || old.position.z != p->position.z))
                            lv->random_order.reset();
                        at->second = {p->player, p->position, p->spectator, p->held};
                    } else if (lv->players.erase(p->player) && nearby) {
                        lv->random_order.reset();
                    }
                }
            }
        } else if (std::holds_alternative<contracts::LevelsStarted>(body)) {
            header.started = now();
            gameplay::restart_weather(header.weather);
            for (auto& lv : levels)
                for (const auto& entry : lv->by_id)
                    if (gameplay::restart_tipped_arrow(*entry.second))
                        lv->store.touch(chunk_of(block_of(entry.second->position)));
        } else if (const auto* write = std::get_if<contracts::CommandStorage>(&body)) {
            const auto& update = storage_updates.emplace_back(input.admission, *write, command_store.apply(*write));
            if (!update.result) result = update.result.error() == gameplay::StorageError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (const auto* bar = std::get_if<contracts::BossMutation>(&body)) {
            const auto& update = boss_updates.emplace_back(input.admission, *bar, bossbars.apply(*bar));
            if (!update.result) result = update.result.error() == gameplay::BossError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (const auto* score = std::get_if<contracts::ScoreMutation>(&body)) {
            auto& update = score_updates.emplace_back(input.admission, *score, scoreboard.apply(*score));
            if (const auto* op = std::get_if<contracts::ScoreMutation::Operate>(&score->write)) {
                const auto value = scoreboard.get({op->source.holder(), op->source.objective()});
                if (value) update.source = *value;
            }
            if (!update.result) result = update.result.error() == gameplay::ScoreError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (auto* rule = std::get_if<contracts::SetGameRule>(&body)) {
            result = gameplay::check_game_rule(bundle(), *rule);
            if (result) gameplay::set_game_rule(bundle(), header.game_rules, *rule);
        } else if (auto* day = std::get_if<contracts::SetDayTime>(&body)) {
            if (day->time < 0) result = invalid;
            else header.day_time = day->time;
        } else if (const auto* mode = std::get_if<contracts::SetDefaultGameMode>(&body)) {
            header.default_game_mode = mode->mode;
        } else if (auto* d = std::get_if<contracts::SetDifficulty>(&body)) {
            if (d->difficulty > contracts::max_difficulty) result = invalid;
            else header.difficulty = d->difficulty;
        } else if (auto* w = std::get_if<contracts::SetWeather>(&body)) {
            if (static_cast<std::uint8_t>(w->kind) >= contracts::weather_kind_count || w->duration < 0) result = invalid;
            else gameplay::set_weather(header.weather, *w, weather);
        } else {
            gameplay::apply_command(*this, input, &poses);
            if (bundle().rules->id == contracts::portal_rules &&
                gameplay::detail::sync_bed_position(*this, body, active().players))
                active().random_order.reset();
            continue;
        }
        record(result ? TraceKind::command_applied : TraceKind::command_rejected, {}, input.admission,
               result ? 0 : static_cast<std::uint64_t>(result.error()), 0);
    }
}

void StrictWorld::scheduled(TickList list) {
    auto& lv = active();
    const auto due = lv.store.drain(list, header.time, bundle().limits.max_scheduled_ticks_per_list);

    // Drain all roots before running the first. Only waiting block roots
    // with rules remain visible. A new pending tick has its own lifetime.
    for (const auto& t : due) {
        lv.scheduled.erase({list, t.pos, t.block, t.registry_target});
        if (list == TickList::block && t.block != BlockType::other) lv.drained.emplace(t.pos, t.block);
    }
    std::uint64_t index = 0;
    for (const auto& t : due) {
        if (list == TickList::block) lv.drained.erase({t.pos, t.block});
        root(list == TickList::block ? Phase::block_ticks : Phase::fluid_ticks, index++);
        gameplay::run_scheduled_tick(*this, list, t);
    }
}

void StrictWorld::update_levels(std::span<const gameplay::Ticket> before, bool arriving) {
    auto& lv = active();
    const bool reconcile = !arriving && std::exchange(lv.reconcile, false);
    auto affected = affected_levels(dimension(), before, tickets.list(), reconcile ? &lv.loaded : nullptr);
    // A temporary border had no surviving load ticket. A new ticket, if
    // any, already contributed its footprint above. Restore reconciles
    // every loaded column, including borders without a ticket.
    // A return can only add or extend a ticket. Keep every temporary
    // hold until the next regular chunk phase.
    if (!arriving) {
        for (auto pos : lv.temporary_borders) affected.try_emplace(pos);
        lv.temporary_borders.clear();
    }
    gameplay::ColumnAccess access;
    if (live_columns && !arriving && !affected.empty()) {
        for (const auto& e : std::as_const(previous).level(dimension()).entities) access.entity(e, previous.time);
        for (auto pos : lv.command_writes) access.write(pos);
    }
    // Coordinate order interleaves departures, status changes and arrivals.
    for (auto& [pos, target] : affected) {
        auto old = lv.loaded.find(pos);
        const auto prior = old == lv.loaded.end() ? gameplay::ChunkLevels{} : old->second;
        if (old != lv.loaded.end() && target.load == contracts::unloaded_level && access.holds(pos)) {
            target = {33, 33};
            lv.temporary_borders.push_back(pos);
            lv.tickets_changed = true;
        }
        if (prior == target) continue;
        if (prior.simulation != target.simulation) lv.random_order.reset();
        const auto status = gameplay::status_of(target.load);
        if (status == ChunkLevel::unloaded) {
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
            lv.loaded.erase(old);
        } else {
            lv.loaded.insert_or_assign(pos, target);
        }
        const bool decorate = (grove || void_start_platform) && dimension() == DimensionId::overworld &&
                              status != ChunkLevel::unloaded && !lv.store.record(pos);
        gameplay::Terrain::FluidUpdates fluids;
        lv.store.set_levels(pos, target, header.time, [this] { drop_cursor(); }, live_columns,
                            dimension() == DimensionId::overworld ? spatial.get() : nullptr, &fluids);
        for (const auto& [at, state] : fluids) {
            const auto due = header.time + (state.is(BlockType::water) ? 5u : 30u);
            if (lv.next_tick == UINT64_MAX || due < header.time) throw std::overflow_error("strict: exhausted terrain schedule");
            const auto key = identities && bundle().rules->id == contracts::portal_rules ? gameplay::fluid_ticks::target(state) : 0;
            lv.store.schedule(TickList::fluid, {at, state.type(), due, 0, lv.next_tick++, key});
            lv.scheduled.emplace(TickList::fluid, at, state.type(), key);
        }
        if (decorate && grove) {
            const auto base = chunk_origin(pos);
            for (const auto& [p, block] : grove->column(pos))
                lv.store.write({base.x + p.x, p.y, base.z + p.z}, block, [this] { drop_cursor(); });
        } else if (decorate && pos.x >= -1 && pos.x <= 1 && pos.z >= -1 && pos.z <= 1) {
            // Clip the feature to this new column. Neither a loaded
            // neighbour nor an edited column can supply its contents.
            const auto origin = chunk_origin(pos, world().min_y + 3);
            const auto cobble = gameplay::registry::find_block(bundle().schema.content_release, "minecraft:cobblestone").value();
            const auto center = BlockState::registered(gameplay::registry::block(cobble).default_state);
            for (int z = std::max(-8, origin.z); z <= std::min(24, origin.z + 15); ++z)
                for (int x = std::max(-8, origin.x); x <= std::min(24, origin.x + 15); ++x)
                    lv.store.write({x, origin.y, z}, x == 8 && z == 8 ? center : gameplay::blocks::stone(),
                                   [this] { drop_cursor(); });
        }
        lv.update_activity(pos);
        if (status == ChunkLevel::unloaded) continue;
        const auto before = gameplay::status_of(prior.load);
        if (before == ChunkLevel::unloaded) {
            record(TraceKind::chunk_loaded, chunk_origin(pos), lv.store.record(pos)->generation, static_cast<unsigned>(status), 0);
        } else if (before != status) {
            record(TraceKind::chunk_level_changed, chunk_origin(pos), static_cast<unsigned>(before), static_cast<unsigned>(status), 0);
        }
    }
}

void StrictWorld::chunks() {
    root(Phase::chunks, 0);
    auto& lv = active();
    if (!tickets.expire(header.time, dimension()).empty()) lv.tickets_changed = true;
    if (std::exchange(lv.tickets_changed, false)) update_levels(previous.tickets);
    lv.command_writes.clear();
    return_entities();
}

void StrictWorld::return_entities() {
    auto& lv = active();
    lv.store.return_entities(header.time, header.next_entity_id, [&](EntityId prior, const Entity& e) {
        auto node = lv.by_id.extract(prior);
        node.key() = e.id;
        lv.by_id.insert(std::move(node));
        if (e.kind == gameplay::EntityKind::ender_pearl) {
            lv.pearls.erase(prior);
            lv.pearls.insert(e.id);
        }
        const auto cell = block_of(e.position);
        appearances.emplace(std::pair{dimension(), e.id}, e);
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
    // Selection depends on simulation levels and presences, never on
    // section contents. Even a stone column consumes precipitation draws.
    if (!lv.random_order) {
        std::vector<ChunkPos> selected;
        for (const auto& [pos, levels] : lv.loaded)
            if (gameplay::random_ticks_run(bundle().rules->random_ticks, levels.simulation, pos, lv.players))
                selected.push_back(pos);
        lv.random_order = gameplay::random_tick_order(std::move(selected));
    }
    std::uint64_t index = 0;
    for (const auto pos : *lv.random_order) {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), pos}, r->random_columns);
#endif
        root(Phase::random_ticks, index++);
        gameplay::run_random_ticks(*this, pos, world().sections());
    }
}

void StrictWorld::block_events() {
    auto& lv = active();
    if (lv.events.empty()) return;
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

bool StrictWorld::hold_pearl(ChunkPos pos) {
    const auto prior = tickets.list();
    if (!tickets.hold_pearl(pos, dimension(), header.time, bundle().limits)) return false;
    active().last_active = header.time;
    // Apply before another projectile can enter this column. The
    // ordered list of entity turns has already been captured.
    update_levels(prior, true);
    return_entities();
    return true;
}

void StrictWorld::tick_entities() {
    auto& lv = active();
    std::vector<EntityId> order;
    for (auto pos : lv.entity_columns) {
        if (!lv.runs(pos, header.time, true)) continue;
        for (const auto& e : lv.store.payload(pos)->entities)
            if (!e->returns) order.push_back(e->id);
    }
    std::ranges::sort(order);
    bool return_ready = false;
    for (std::size_t slot = 0; slot < order.size(); ++slot) {
        const auto id = order[slot];
        root(Phase::entities, id.value);
        if (bundle().rules->id == contracts::portal_rules) {
            const auto* e = lv.find(id);
            if (e && gameplay::detail::transferring_item(*this, *e)) {
                const bool to_end = e->item().portal.pending;
                if (to_end && end_arrivals.empty()) {
                    gameplay::detail::request_end_platform(tickets, header.time, bundle().limits);
                    level(DimensionId::the_end).tickets_changed = true;
                }
                const auto cell = block_of(e->position);
                const auto from = chunk_of(cell);
                auto& items = lv.store.entities(from);
                const auto it = std::ranges::find(items, e, [](const auto& entry) { return entry.get(); });
                if (it == items.end()) throw std::logic_error("strict: missing traveller");
                record(TraceKind::entity_removed, cell, id.value,
                       static_cast<std::uint64_t>(gameplay::RemovalReason::changed_dimension), 0);
                auto traveller = std::move(*it);
                items.erase(it);
                lv.by_id.erase(id);
                lv.update_activity(from);
                if (to_end) {
                    end_arrivals.push_back(std::move(traveller));
                } else if (traveller->item().portal.nether_entry) {
                    auto trip = gameplay::detail::plan_trip(*this, *traveller);
                    if (dimension() == DimensionId::overworld) {
                        constexpr auto dest = DimensionId::the_nether;
                        level(dest).store.find_portal(trip.search);
                        gameplay::detail::request_gate_column(tickets, header.time, bundle().limits, dest, trip.search);
                        level(dest).tickets_changed = true;
                        nether_arrivals.emplace_back(std::move(traveller), std::move(trip));
                    } else {
                        constexpr auto dest = DimensionId::overworld;
                        enter(dest);
                        active().store.find_portal(trip.search);
                        const auto old = tickets.list();
                        gameplay::detail::request_gate_column(tickets, header.time, bundle().limits, dest, trip.search);
                        update_levels(old, true);
                        return_entities();
                        active().last_active = header.time;
                        gameplay::detail::finish_trip(*this, *traveller, trip);
                        publish_traveller(std::move(traveller));
                        enter(DimensionId::the_nether);
                    }
                } else {
                    // The overworld has already completed its own entity
                    // phase. Only activate the landing and publish the item.
                    enter(DimensionId::overworld);
                    if (!return_ready) {
                        const auto old = tickets.list();
                        gameplay::detail::request_return_column(tickets, header.time, bundle().limits, overworld_spawn);
                        update_levels(old, true);
                        return_entities();
                        active().last_active = header.time;
                        return_ready = true;
                    }
                    gameplay::detail::return_arrival(*this, *traveller, overworld_spawn, overworld_spawn_angle);
                    publish_traveller(std::move(traveller));
                    enter(DimensionId::the_end);
                }
                continue;
            }
        }
        gameplay::detail::run_entity_turn(*this, id, {slot, header.started});
    }
}

void StrictWorld::publish_traveller(std::unique_ptr<Entity> item) {
    auto& lv = active();
    auto& e = *item;
    const auto target = chunk_of(block_of(e.position));
    if (!lv.store.generation(target)) throw std::logic_error("strict: missing portal landing");
    if (!lv.by_id.emplace(e.id, &e).second) throw std::logic_error("strict: duplicate traveller");
    if (e.kind == gameplay::EntityKind::ender_pearl) lv.pearls.insert(e.id);
    lv.store.entities(target).push_back(std::move(item));
    lv.update_activity(target);
    appearances.emplace(std::pair{dimension(), e.id}, e);
    gameplay::detail::record_arrival(*this, e);
}

void StrictWorld::accept_nether_arrivals() {
    root(Phase::chunks, 1);
    active().last_active = header.time;
    for (auto& [item, trip] : nether_arrivals) {
        // An earlier traveller may just have built a suitable exit.
        if (!trip.search.nearest()) active().store.find_portal(trip.search);
        gameplay::detail::finish_trip(*this, *item, trip);
        publish_traveller(std::move(item));
    }
    nether_arrivals.clear();
}

void StrictWorld::accept_end_arrivals() {
    root(Phase::chunks, 1);
    active().last_active = header.time;
    gameplay::detail::place_end_platform(*this);
    for (auto& item : end_arrivals) {
        gameplay::detail::end_arrival(*item);
        publish_traveller(std::move(item));
    }
    end_arrivals.clear();
}

void StrictWorld::tick_block_entities() {
    auto& lv = active();
    std::vector<std::pair<std::uint64_t, BlockPos>> order;
    for (auto c : lv.block_entity_columns) {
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

void StrictWorld::begin_tick(const ChangeFeed& changes) {
    if (header.time == UINT64_MAX) throw std::overflow_error("strict: time exhausted");
    ++header.time;
    std::swap(previous, current);
    if (!changes.blocks.empty() || !changes.chunks.empty()) {
        for (auto id : contracts::level_order)
            if (auto& cache = lights[static_cast<std::size_t>(id)])
                cache->refresh(id, changes, level(id).store, previous.time);
    }
    for (auto id : contracts::level_order) {
        auto& lv = level(id);
        lv.store.resume(header.time);
        auto& updated = reuse[static_cast<std::size_t>(id)].inhabited;
        lv.prior_inhabited.swap(updated);
        updated.clear();
    }
    if (identities) identities->begin(previous);
    appearances.clear();
    records.clear();
    score_updates.clear();
    boss_updates.clear();
    storage_updates.clear();
    auto& poses = pending.emplace(gameplay::weather_stream(seed, header.time)).poses;
    if (contracts::has_player_rules(bundle().rules->id)) {
        for (auto id : contracts::level_order) {
            if (level(id).players.empty()) continue;
            enter(id);
            for (const auto& [key, p] : active().players)
                poses.sample(*this, key, p.position, p.spectator);
        }
    }
}

CommandPrefix StrictWorld::apply_command_prefix(const std::vector<contracts::Command>& inputs, const ChangeFeed& changes) {
    if (inputs.empty()) throw std::invalid_argument("strict: empty command prefix");
    const auto first = pending ? pending->next_root : 0;
    const auto score_offset = pending ? score_updates.size() : 0;
    const auto boss_offset = pending ? boss_updates.size() : 0;
    const auto storage_offset = pending ? storage_updates.size() : 0;
    const auto offset = pending ? records.size() : 0;
    commands(inputs, changes);
    auto result = capture_command_prefix(header.time, first, std::span(records).subspan(offset), inventories);
    result.scores.assign(score_updates.begin() + score_offset, score_updates.end());
    result.bossbars.assign(boss_updates.begin() + boss_offset, boss_updates.end());
    result.command_storage.assign(storage_updates.begin() + storage_offset, storage_updates.end());
    failed = false;
    return result;
}

void StrictWorld::advance(const std::vector<contracts::Command>& inputs, const ChangeFeed& changes) {
    commands(inputs, changes);
    gameplay::advance_weather(header.weather, game_rule("doWeatherCycle") != 0, pending->weather);
    bool skipped = false;
    if (bundle().rules->id == contracts::portal_rules && !level(DimensionId::overworld).players.empty()) {
        enter(DimensionId::overworld);
        skipped = gameplay::detail::finish_night(*this, active().players, header.weather, header.day_time);
    }
    darken = gameplay::sky_darken(header.weather, header.day_time);
    if (game_rule("doDaylightCycle")) {
        if (header.day_time == INT64_MAX) throw std::overflow_error("strict: day time exhausted");
        ++header.day_time;
    }
    // Wait for the last command before allocating IDs. A join followed
    // by another disconnect keeps the flights in the player record.
    std::vector<std::pair<DimensionId, Entity>> returning;
    for (const auto owner : pending->pearl_returns) {
        auto& saved = player(owner).pearls;
        for (const auto& p : saved) {
            if (header.next_entity_id == UINT64_MAX ||
                !tickets.hold_pearl(chunk_of(block_of(p.position)), p.dimension, header.time, bundle().limits))
                throw std::overflow_error("strict: pearl return exhausted");
            level(p.dimension).tickets_changed = true;
            returning.emplace_back(p.dimension, p.resume(owner, {header.next_entity_id++}));
        }
        saved.clear();
    }
    // Forward transfers share the destination's ordinary load pass.
    // Delay their presence until its own avatars have taken their turn.
    std::vector<gameplay::detail::PlayerTrip> arrivals;
    for (auto id : contracts::level_order) {
        enter(id);
        scheduled(TickList::block);
        scheduled(TickList::fluid);
        chunks();
        for (auto& [host, e] : returning) {
            if (host != id) continue;
            active().last_active = header.time;
            publish_traveller(std::make_unique<Entity>(std::move(e)));
        }
        if (id == DimensionId::the_nether && !nether_arrivals.empty()) accept_nether_arrivals();
        if (id == DimensionId::the_end && !end_arrivals.empty()) accept_end_arrivals();
        auto& lv = active();
        std::vector<Presence> incoming;
        for (auto& trip : arrivals) {
            if (trip.destination != id) continue;
            if (incoming.empty()) root(Phase::chunks, 2);
            if (trip.gate && !trip.gate->search.nearest()) lv.store.find_portal(trip.gate->search);
            incoming.push_back(gameplay::detail::land_player(*this, trip, overworld_spawn_angle));
            lv.last_active = header.time;
        }
        if (lv.loaded.empty()) continue;
        const bool busy = !lv.players.empty() || tickets.keeps_active(id);
        if (busy) lv.last_active = header.time;
        if (native_plains_habitat && id == DimensionId::overworld && header.time % 400 == 0 &&
            !lv.players.empty() && game_rule("doMobSpawning")) {
            std::vector<ChunkPos> habitat;
            for (const auto& [pos, levels] : lv.loaded)
                if (lv.runs(pos, header.time, true) && gameplay::player_near(lv.players, pos))
                    habitat.push_back(pos);
            root(Phase::chunks, 3);
            gameplay::animal::natural_groups(*this, overworld_spawn, std::move(habitat));
        }
        if (bundle().rules->id == contracts::portal_rules && !lv.players.empty()) {
            auto& updated = reuse[static_cast<std::size_t>(id)].inhabited;
            // Both versions use the load ticket, even outside simulation
            // distance. Only 1.21.8 includes the first outer ring.
            const auto maximum = bundle().protocol == 772 ? 32 : 31;
            for (const auto& [pos, levels] : lv.loaded)
                if (levels.load <= maximum && gameplay::player_near(lv.players, pos) && lv.store.inhabit(pos))
                    updated.push_back(pos);
        }
        random_ticks();
        block_events();
        if (gameplay::level_awake(busy, header.time, lv.last_active, header.started)) {
            if (contracts::has_player_rules(bundle().rules->id) && !lv.players.empty()) {
                root(Phase::entities, 0);
                if (gameplay::tick_avatars(*this, lv.players, pending->poses, header.weather.rain_visible(), skipped))
                    lv.random_order.reset();
                if (bundle().rules->id == contracts::portal_rules) {
                    const auto departed = std::erase_if(lv.players, [&](const auto& entry) {
                        const auto key = entry.first;
                        auto& avatar = player(key).avatar.value();
                        auto trip = gameplay::detail::player_portal_turn(
                            *this, key, avatar, pending->poses.get(key).pose, overworld_spawn);
                        if (!trip) return avatar.awaiting_credits;
                        const auto to = trip->destination;
                        auto& dst = level(to);
                        if (trip->gate) dst.store.find_portal(trip->gate->search);
                        if (to != DimensionId::overworld && !trip->personal) {
                            gameplay::detail::request_player_landing(tickets, header.time, bundle().limits, *trip);
                            dst.tickets_changed = true;
                            arrivals.push_back(std::move(*trip));
                        } else {
                            const auto load = [&] {
                                enter(trip->destination);
                                const auto before = tickets.list();
                                gameplay::detail::request_player_landing(tickets, header.time, bundle().limits, *trip);
                                update_levels(before, true);
                                return_entities();
                            };
                            load();
                            if (!gameplay::detail::resolve_player_return(*this, *trip)) load();
                            auto& arrival = active();
                            arrival.last_active = header.time;
                            arrival.random_order.reset();
                            auto p = gameplay::detail::land_player(*this, *trip, overworld_spawn_angle);
                            if (trip->destination == id) incoming.push_back(p);
                            else if (!arrival.players.emplace(key, p).second)
                                throw std::logic_error("strict: duplicate returning player");
                            enter(id);
                        }
                        return true;
                    });
                    if (departed) lv.random_order.reset();
                }
            }
            for (const auto& p : incoming) {
                if (!lv.players.emplace(p.player, p).second) throw std::logic_error("strict: duplicate arrival");
                lv.random_order.reset();
            }
            tick_entities();
            tick_block_entities();
        }
    }
    gameplay::apply_ignitions(*this, pending->ignitions);
    if (!maps.empty()) {
        root(Phase::commands, 0);
        gameplay::forget_map_holders(*this);
        for (auto id : contracts::level_order)
            if (!level(id).players.empty()) {
                enter(id);
                gameplay::explore_held_maps(*this);
            }
    }
    // Prefixes publish ordered outcomes. Materialize the immutable board
    // only once when the tick closes, even after many prefixes.
    if (!score_updates.empty()) header.scores = gameplay::ScoreSnapshot(scoreboard.image());
    if (std::ranges::any_of(boss_updates, [](const auto& write) { return write.result.has_value(); }))
        header.bossbars = gameplay::BossSnapshot(bossbars.image());
    if (std::ranges::any_of(storage_updates, [](const auto& write) { return write.result.has_value(); }))
        header.command_storage = gameplay::StorageSnapshot(command_store.image());
    current = snapshot();
    pending.reset();
    failed = false;
}

} // namespace circuit::runtime::detail
