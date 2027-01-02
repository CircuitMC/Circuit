// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/game_data.hpp>
#include "block_program_state.hpp"
#include "../gameplay/player_section.hpp"
#include "../gameplay/end_arena.hpp"
#include <circuit/gameplay/avatars.hpp>
#include "../gameplay/effect_commands.hpp"
#include "../gameplay/entity_turn.hpp"
#include "../gameplay/fishing.hpp"
#include "../gameplay/arrow_clock.hpp"
#include "../gameplay/passive_spawn.hpp"
#include "../gameplay/fish_population.hpp"
#include "../gameplay/random_sections.hpp"
#include "../gameplay/monster_spawn.hpp"
#include "../gameplay/raid.hpp"
#include "strict_world.hpp"
#include <circuit/gameplay/structure_window.hpp>
#include "../gameplay/generated_column.hpp"
#include "../gameplay/column_access.hpp"
#include "../gameplay/item_travel.hpp"
#include "../gameplay/entity_travel.hpp"
#include "../gameplay/player_travel.hpp"
#include "../gameplay/player_spawn.hpp"
#include "../gameplay/pearl_resume.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <unordered_map>
#include <utility>
#include <iterator>
#include <circuit/gameplay/sky.hpp>

#ifdef CIRCUIT_BENCH_RESOURCES
#include "../../tools/bench/resources.hpp"
#endif

namespace circuit::runtime::detail {
using contracts::TraceKind;
using gameplay::ChunkLevel;

namespace {
// The center of a chunk within 128 blocks is at most eight chunks
// away on either axis. Each player therefore reaches at most four
// groups of 16 by 16 chunks. Keep the exact distance test within each.
class NearbyPlayers {
    static constexpr std::size_t threshold = 16;
    const std::map<PlayerKey, Presence>& players_;
    std::unordered_map<ChunkPos, std::vector<Presence>> groups_;

public:
    explicit NearbyPlayers(const std::map<PlayerKey, Presence>& players) : players_(players) {
        if (players.size() < threshold) return;
        for (const auto& [key, p] : players) {
            if (p.spectator) continue;
            const auto at = contracts::chunk_of(contracts::block_of({p.position.x, 0, p.position.z}));
            for (int x = (at.x - 8) >> 4; x <= (at.x + 8) >> 4; ++x)
                for (int z = (at.z - 8) >> 4; z <= (at.z + 8) >> 4; ++z)
                    groups_[{x, z}].push_back(p);
        }
    }

    bool operator()(ChunkPos pos) const {
        if (players_.size() < threshold) return gameplay::player_near(players_, pos);
        const auto it = groups_.find({pos.x >> 4, pos.z >> 4});
        return it != groups_.end() && gameplay::player_near(it->second, pos);
    }
};
} // namespace

bool StrictLevel::runs(ChunkPos column, Tick now, bool entities) const {
    const auto* c = store.record(column);
    if (!c || c->level == ChunkLevel::unloaded || c->resumes > now) return false;
    return entities ? gameplay::entity_ticking(c->simulation) : gameplay::block_ticking(c->simulation);
}

void StrictLevel::update_activity(ChunkPos pos) {
    const auto* record = store.record(pos);
    const auto* data = store.payload(pos);
    const auto update = [pos](auto& columns, bool present) {
        if (present) return columns.insert(pos).second;
        return columns.erase(pos) != 0;
    };
    update(entity_columns, data && gameplay::entity_ticking(record->simulation) && !data->entities.empty());
    if (update(block_entity_columns, data && gameplay::block_ticking(record->simulation) && !data->block_entities.empty()))
        block_order_stale = true;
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
    auto& [weather, ignitions, poses, hands, index, pearl_returns, strays, cut_lines] = *pending;
    for (const auto& input : inputs) {
        enter(input.dimension);
        root(Phase::commands, index++);
        start_unit(unit::Command{input.admission});
        contracts::Result<void> result;
        const auto invalid = std::unexpected(contracts::ErrorCode::invalid_argument);
        const auto& body = input.body;
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(input.dimension))) result = invalid;
        else if (identities && !identities->admit(body)) result = std::unexpected(contracts::ErrorCode::occupied);
        else if (auto* add = contracts::get_if<contracts::AddTicket>(&body)) {
            result = tickets.add(*add, dimension(), header.time, bundle().limits);
            if (result) active().tickets_changed = true;
        } else if (auto* remove = contracts::get_if<contracts::RemoveTicket>(&body)) {
            // IDs are global. The command can remove a different level's ticket.
            result = tickets.remove(remove->ticket);
            if (result) {
                // A ticket added in this batch already marked its own level.
                const auto prior = std::ranges::lower_bound(previous.tickets, remove->ticket, {}, &gameplay::Ticket::id);
                if (prior != previous.tickets.end() && prior->id == remove->ticket)
                    level(prior->dimension).tickets_changed = true;
            }
        } else if (const auto* a = contracts::get_if<contracts::PlayerAttack>(&body)) {
            const auto dead = gameplay::apply_attack(*this, *a, input.admission, ignitions, hands);
            if (!dead) result = std::unexpected(dead.error());
            else if (!dead->empty()) {
                for (const auto& key : *dead) active().players.erase(key);
                active().random_order.reset();
            }
        } else if (const auto* boat = contracts::get_if<contracts::PlayerBoat>(&body);
                   boat && boat->action == contracts::PlayerBoat::Action::strike) {
            result = gameplay::apply_boat_attack(*this, *boat, input.admission, hands, poses);
        } else if (const auto* cart = contracts::get_if<contracts::PlayerCart>(&body); cart && cart->attack) {
            result = gameplay::apply_cart_attack(*this, *cart, input.admission, hands, poses);
        } else if (const auto* strike = contracts::get_if<contracts::PlayerAttackAnimal>(&body)) {
            const auto dead = gameplay::apply_attack_animal(*this, *strike, input.admission, ignitions, hands, poses);
            if (!dead) result = std::unexpected(dead.error());
            else if (!dead->empty()) {
                for (const auto& key : *dead) active().players.erase(key);
                active().random_order.reset();
            }
        } else if (const auto* move = contracts::get_if<contracts::PlayerTransport>(&body)) {
            if (!transport_player(*move, input.dimension)) result = std::unexpected(contracts::ErrorCode::not_usable);
        } else if (gameplay::avatar_input(body)) {
            if (auto stray = gameplay::detail::boats::left_behind(*this, body, pearl_returns)) strays.push_back(std::move(*stray));
            const auto check = gameplay::detail::check_pearl_return(*this, body, header.next_entity_id);
            auto parked = gameplay::detail::boats::parking(*this, body);
            if (const auto from = check ? gameplay::departure(*this, body) : std::nullopt) {
                const auto to = dimension();
                enter(*from);
                gameplay::depart(*this, contracts::get<contracts::PlayerPresence>(body).player);
                enter(to);
            }
            const auto p = check ? gameplay::apply_avatar(*this, body, poses, hands) :
                                   contracts::Result<contracts::PlayerPresence>(std::unexpected(check.error()));
            if (!p) result = std::unexpected(p.error());
            else {
                if (!p->present && contracts::holds_alternative<contracts::PlayerPresence>(body)) {
                    pearl_returns.erase(p->player);
                    if (!parked.empty()) gameplay::detail::boats::park(*this, p->player, std::move(parked),
                        [this](EntityId id) { detach_entity(id, false); });
                    suspend_pearls(p->player);
                    for (const auto& level : levels) {
                        if (const auto it = level->lines.find(p->player); it != level->lines.end())
                            cut_lines.insert(level->by_id.at(it->second)->uuid);
                    }
                } else if (p->present) {
                    if (const auto* inv = peek_player(p->player); inv && (!inv->pearls.empty() || !inv->saved_boat.empty()))
                        pearl_returns.try_emplace(p->player, inv->avatar.value().dimension);
                }
                auto destination = dimension();
                if (contracts::holds_alternative<contracts::PlayerRespawn>(body)) {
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
                        const Presence next{p->player, p->position, p->spectator, p->held};
                        if (bundle().rules->id == contracts::portal_rules)
                            gameplay::detail::update_presence(lv->players, lv->section_occupants(), at->second, next, added);
                        else at->second = next;
                    } else if (lv->players.erase(p->player) && nearby) {
                        lv->random_order.reset();
                    }
                }
            }
        } else if (contracts::holds_alternative<contracts::LevelsStarted>(body)) {
            header.started = now();
            if (!block_interpreter.on_load.empty())
                (void)header.schedule.add({static_cast<std::int64_t>(header.time) - 1, true, "minecraft:load"}, true);
            gameplay::restart_weather(header.weather);
            for (auto& lv : levels) {
                for (const auto& [id, e] : lv->by_id)
                    if (e->kind == gameplay::EntityKind::arrow) {
                        lv->store.touch(chunk_of(block_of(e->position)));
                        gameplay::restart_arrow_clock(*e, data());
                    }
                for (const auto& entry : lv->lines)
                    cut_lines.insert(lv->by_id.at(entry.second)->uuid);
            }
        } else if (const auto* place = contracts::get_if<contracts::StoredPlacement>(&body)) {
            auto outcome = gameplay::apply_stored_placement(*this, input.admission, *place, scoreboard,
                                                           command_store, placement_budget, store_number);
            placement_updates.emplace_back(input.admission, *place, std::move(outcome));
            continue;
        } else if (const auto* write = contracts::get_if<contracts::CommandStorage>(&body)) {
            const auto& update = storage_updates.emplace_back(input.admission, *write, command_store.apply(*write));
            if (!update.result) result = update.result.error() == gameplay::StorageError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (const auto* bar = contracts::get_if<contracts::BossMutation>(&body)) {
            const auto& update = boss_updates.emplace_back(input.admission, *bar, bossbars.apply(*bar));
            if (!update.result) result = update.result.error() == gameplay::BossError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (const auto* score = contracts::get_if<contracts::ScoreMutation>(&body)) {
            auto& update = score_updates.emplace_back(input.admission, *score, scoreboard.apply(*score));
            if (update.result) update.profiles = gameplay::score_events::labels(*this, scoreboard, *score);
            if (const auto* op = std::get_if<contracts::ScoreMutation::Operate>(&score->write)) {
                const auto value = scoreboard.get({op->source.holder(), op->source.objective()});
                if (value) update.source = *value;
            }
            if (!update.result) result = update.result.error() == gameplay::ScoreError::capacity
                ? std::unexpected(contracts::ErrorCode::capacity_exceeded) : invalid;
        } else if (auto* rule = contracts::get_if<contracts::SetGameRule>(&body)) {
            result = gameplay::check_game_rule(bundle(), *rule, packs && packs->minecart_improvements);
            if (result) gameplay::set_game_rule(bundle(), header.game_rules, *rule);
        } else if (auto* day = contracts::get_if<contracts::SetDayTime>(&body)) {
            if (day->time < 0) result = invalid;
            else header.day_time = day->time;
        } else if (const auto* mode = contracts::get_if<contracts::SetDefaultGameMode>(&body)) {
            header.default_game_mode = mode->mode;
        } else if (const auto* home = contracts::get_if<contracts::SetWorldSpawn>(&body)) {
            header.world_spawn = *home;
        } else if (const auto* change = contracts::get_if<contracts::WorldBorderChange>(&body)) {
            change->apply(header.border);
        } else if (const auto* setting = contracts::get_if<contracts::SetCommandBlocks>(&body)) {
            header.command_blocks = setting->enabled;
            header.forced_modes = setting->force_modes;
        } else if (const auto* host = contracts::get_if<contracts::SetHostRules>(&body)) {
            header.host_rules = gameplay::limited_updates(host->rules);
            if (host->rules.hardcore) header.difficulty = contracts::max_difficulty;
        } else if (auto* d = contracts::get_if<contracts::SetDifficulty>(&body)) {
            if (d->difficulty > contracts::max_difficulty) result = invalid;
            else if (!header.host_rules.hardcore) header.difficulty = d->difficulty;
        } else if (auto* w = contracts::get_if<contracts::SetWeather>(&body)) {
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
    end_units();
}

BlockProgramState StrictWorld::command_program() {
    return {*this, block_interpreter, header.game_rules, header.day_time, header.weather,
            pending->weather, header.difficulty, header.default_game_mode, header.world_spawn, header.border, scoreboard, command_store,
            placement_budget, store_number, score_updates, storage_updates, placement_updates,
            tickets, [this](DimensionId id) {
                level(id).tickets_changed = true;
                level(id).reconcile = true;
            }, bossbars, boss_updates,
            block_effects, function_budget,
            pending->poses, pending->hands};
}

gameplay::command_cell::Reply StrictWorld::run_command_block(BlockPos pos, const contracts::CommandMemory& memory, EntityId vehicle) {
    return command_program().run(pos, memory, vehicle);
}

// The due functions are the first roots of the overworld's block ticks.
std::uint64_t StrictWorld::scheduled_functions() {
    std::uint64_t index{};
    if (!enchanting.empty()) {
        enter(DimensionId::overworld);
        root(Phase::block_ticks, index++);
        command_program().run_effects(enchanting);
    }
    for (const auto& command : std::exchange(running, {})) {
        enter(DimensionId::overworld);
        root(Phase::block_ticks, index);
        start_unit(unit::QueuedCommand{index++});
        command_program().run_command(command);
    }
    end_units();
    const auto now = static_cast<std::int64_t>(header.time);
    // Without work left they stay due and come first in the next tick.
    const auto call = [&](const gameplay::FunctionSchedule::Entry& entry, bool early) {
        enter(DimensionId::overworld);
        root(Phase::block_ticks, index++);
        start_unit(unit::ScheduledFunction{entry.id, entry.tag, entry.due});
        command_program().run_function(shared_spawn(), entry, early);
    };
    if (!function_budget.empty())
        for (const auto& entry : BlockProgramState::early_functions(header.schedule, block_interpreter, now))
            if (!function_budget.empty()) call(entry, true);
    while (!function_budget.empty()) {
        const auto entry = header.schedule.take_due(now);
        if (!entry) break;
        call(*entry, false);
    }
    end_units();
    return index;
}

void StrictWorld::scheduled(TickList list, std::uint64_t index) {
    auto& lv = active();
    const auto due = lv.store.drain(list, header.time, bundle().limits.max_scheduled_ticks_per_list);

    // Drain all roots before running the first. Only waiting block roots
    // with rules remain visible. A new pending tick has its own lifetime.
    for (const auto& t : due) {
        lv.scheduled.erase({list, t.pos, t.block, t.registry_target});
        if (list == TickList::block && gameplay::drained_tick_counts(bundle().rules->id, t.block)) lv.drained.emplace(t.pos, t.block);
    }
    for (const auto& t : due) {
        if (list == TickList::block) lv.drained.erase({t.pos, t.block});
        root(list == TickList::block ? Phase::block_ticks : Phase::fluid_ticks, index++);
        start_unit(unit::ScheduledTick{list, t});
        gameplay::run_scheduled_tick(*this, list, t);
    }
    end_units();
}

void StrictWorld::update_levels(std::span<const gameplay::Ticket> before, bool arriving) {
    auto& lv = active();
    const bool reconcile = !arriving && std::exchange(lv.reconcile, false);
    // Temporary holds end only in the regular chunk stage.
    auto affected = affected_levels(dimension(), before, tickets.list(), reconcile ? &lv.loaded : nullptr,
                                    arriving ? std::span<const ChunkPos>{} : lv.temporary_borders);
    if (!arriving) lv.temporary_borders.clear();
    gameplay::ColumnAccess access;
    if (live_columns && !arriving && !affected.empty()) {
        for (const auto& step : lv.store.stepped()) access.entity(step.column, step.kind);
        // Merge surviving hoppers with those removed earlier this tick.
        auto& hoppers = lv.hopper_visits;
        for (const auto c : lv.block_entity_columns)
            for (const auto& [pos, be] : lv.store.payload(c)->block_entities)
                if (access.ticked_hopper(*be, previous.time)) hoppers.emplace_back(be->order, pos);
        std::ranges::sort(hoppers);
        for (const auto& [order, pos] : hoppers) access.hopper(pos);
        for (auto pos : lv.command_writes) access.write(pos);
    }
    // Coordinate order interleaves departures, status changes and arrivals.
    for (auto& [pos, target] : affected) {
        if (target.load == contracts::unloaded_level && access.holds(pos) && lv.loaded.contains(pos)) {
            target = {33, 33};
            lv.temporary_borders.push_back(pos);
            lv.tickets_changed = true;
        }
        // Entities that stood in a column with ticking blocks only start a
        // tick later. A rise from border level has no recording.
        if (const auto prior = lv.loaded.find(pos); live_columns && !arriving && prior != lv.loaded.end() &&
            prior->second.simulation == 32 && gameplay::entity_ticking(target.simulation))
            lv.raised.insert(pos);
        set_column_levels(pos, target, false);
    }
}

bool StrictWorld::placement_columns(std::span<const ChunkPos> columns, PlacementPass pass,
                                    gameplay::StructureWindow& window) {
    if (phase != Phase::commands || bundle().rules->id != contracts::portal_rules ||
        columns.size() > contracts::StoredPlacement::max_cells) return false;
    const auto& lv = active();
    if (pass == PlacementPass::check) {
        if (header.time > UINT64_MAX - 30) return false;
        for (auto pos : columns) {
            const auto* entry = lv.store.record(pos);
            if (entry && (entry->level != ChunkLevel::unloaded || entry->generation == UINT32_MAX)) return false;
        }
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        return window.prepare(bundle(), dimension(), columns, source.get(), lv.store.pending_structures(),
                              lv.store.pending_bytes(), [&](ChunkPos pos) -> std::optional<gameplay::ColumnStructures> {
            if (const auto* entry = lv.store.record(pos)) return entry->structures;
            return {};
        });
    }
    const auto levels = pass == PlacementPass::enter ? gameplay::ChunkLevels{33, 33} : gameplay::ChunkLevels{};
    for (auto pos : columns)
        set_column_levels(pos, levels, true, pass == PlacementPass::enter ? window.find(pos) : nullptr);
    return true;
}

// A temporary visit ends at the current command time. Saving it at
// the following tick would age a pending update on every repeated fill.
void StrictWorld::set_column_levels(ChunkPos pos, gameplay::ChunkLevels target, bool temporary,
                                    gameplay::StructureBirth* prepared) {
    auto& lv = active();
    const auto old = lv.loaded.find(pos);
    const auto prior = old == lv.loaded.end() ? gameplay::ChunkLevels{} : old->second;
    if (prior == target) return;
    if (prior.simulation != target.simulation) lv.random_order.reset();
    const auto status = gameplay::status_of(target.load);
    const bool first = status != ChunkLevel::unloaded && !lv.store.record(pos);
    const auto& program = structure_programs[static_cast<std::size_t>(dimension())];
    std::optional<gameplay::StructureBirth> structures;
    if (first && program) {
        const auto& prior_stages = lv.store.pending_structures();
        const auto stage = prior_stages.find(pos);
        const gameplay::StructureProgram::Existing existing =
            [&](ChunkPos p) -> std::optional<gameplay::ColumnStructures> {
                if (const auto* entry = lv.store.record(p)) return entry->structures;
                if (const auto it = prior_stages.find(p); it != prior_stages.end()) return it->second.structures();
                return {};
            };
        if (temporary && !prepared) throw std::logic_error("missing temporary structure plan");
        const auto partial = [&](ChunkPos key) -> const gameplay::PendingStructureColumn* {
            const auto it = prior_stages.find(key);
            return it != prior_stages.end() ? &it->second : nullptr;
        };
        if (prepared) {
            std::size_t metadata = 64u << 20;
            if (!prepared->prepare(bundle(), dimension(), pos, existing, partial, metadata))
                throw std::logic_error("invalid structure column");
            if (!lv.store.pending_after(pos, *prepared)) throw std::runtime_error("structure origin budget or ownership");
            structures.emplace(std::move(*prepared));
        } else {
            structures.emplace(program->settle(bundle(), dimension(), pos, stage == prior_stages.end() ? nullptr : &stage->second,
                existing, partial, [&](const auto& birth) { return lv.store.pending_after(pos, birth).has_value(); }));
        }
    } else if (first && lv.store.pending_structures().contains(pos))
        throw std::runtime_error("unfinished structure column requires its generation stage");
    if (structures) gameplay::check_structure_loot(data(), *structures);
    const auto* terrain = spatial ? spatial->select(dimension()) : nullptr;
    std::optional<gameplay::GeneratedColumn> generated;
    if (first && terrain) generated.emplace(*terrain, pos, *this);
    if (status == ChunkLevel::unloaded) {
        gameplay::detail::boats::gather(*this, pos);
        record(TraceKind::chunk_unloaded, chunk_origin(pos), lv.store.record(pos)->generation, 0, 0);
        if (const auto* data = lv.store.payload(pos)) {
            std::vector<const Entity*> leaving;
            for (const auto& e : data->entities) {
                lv.forget_entity(e->id);
                if (!e->returns) leaving.push_back(e.get());
            }
            std::ranges::sort(leaving, {}, &Entity::id);
            for (auto* e : leaving)
                record(TraceKind::entity_removed, block_of(e->position), e->id.value,
                       static_cast<std::uint64_t>(gameplay::RemovalReason::unloaded), 0);
        }
        lv.coverage_changed = true;
        lv.loaded.erase(old);
    } else {
        if (old == lv.loaded.end()) lv.coverage_changed = true;
        lv.loaded.insert_or_assign(pos, target);
    }
    const bool decorate = first && (grove || void_start_platform) && dimension() == DimensionId::overworld;
    lv.store.set_levels(pos, target, header.time, [this] { drop_sections(); }, temporary || live_columns,
                        terrain, generated ? &*generated : nullptr, &lv.next_block_entity,
                        structures ? &*structures : nullptr);
    if (status == ChunkLevel::unloaded) lv.store.save_moving_blocks(pos, bundle());
    if (structures)
        for (const auto& [p, state] : structures->writes)
            lv.store.write(p, state, [this] { drop_sections(); });
    if (generated) for (const auto& [at, state, wait, of_block] : generated->fluids) {
        const auto delay = wait ? *wait : state.is(BlockType::water) ? 5u : dimension() == DimensionId::the_nether &&
                           bundle().rules->id == contracts::portal_rules ? 10u : 30u;
        const auto due = header.time + delay;
        if (lv.next_tick == UINT64_MAX || due < header.time) throw std::overflow_error("strict: exhausted terrain schedule");
        const auto list = of_block ? TickList::block : TickList::fluid;
        const auto key = of_block ? (state.is(BlockType::other) ? gameplay::registry_tick_target(state) : 0) :
            identities && bundle().rules->id == contracts::portal_rules ? gameplay::fluid_ticks::target(state) : 0;
        lv.store.schedule(list, {at, state.type(), due, 0, lv.next_tick++, key});
        lv.scheduled.emplace(list, at, state.type(), key);
    }
    if (decorate && grove) {
        const auto base = chunk_origin(pos);
        for (const auto& [p, block] : grove->column(pos))
            lv.store.write({base.x + p.x, p.y, base.z + p.z}, block, [this] { drop_sections(); });
    } else if (decorate && pos.x >= -1 && pos.x <= 1 && pos.z >= -1 && pos.z <= 1) {
        // Clip the feature to this new column. Neither a loaded
        // neighbour nor an edited column can supply its contents.
        const auto origin = chunk_origin(pos, world().min_y + 3);
        const auto cobble = gameplay::registry::find_block(bundle().schema.content_release, "minecraft:cobblestone").value();
        const auto center = BlockState::registered(gameplay::registry::block(cobble).default_state);
        for (int z = std::max(-8, origin.z); z <= std::min(24, origin.z + 15); ++z)
            for (int x = std::max(-8, origin.x); x <= std::min(24, origin.x + 15); ++x)
                lv.store.write({x, origin.y, z}, x == 8 && z == 8 ? center : gameplay::blocks::stone(),
                               [this] { drop_sections(); });
    }
    lv.update_activity(pos);
    if (status == ChunkLevel::unloaded) return;
    const auto before = gameplay::status_of(prior.load);
    if (before == ChunkLevel::unloaded) {
        record(TraceKind::chunk_loaded, chunk_origin(pos), lv.store.record(pos)->generation, static_cast<unsigned>(status), 0);
        if (generated) gameplay::Terrain::install_entities(*this, generated->residents);
        if (first && structures) structures->install_residents(*this);
        if (first && terrain && native_plains_habitat) gameplay::animal::first_animals(*this, pos, seed);
    } else if (before != status) {
        record(TraceKind::chunk_level_changed, chunk_origin(pos), static_cast<unsigned>(before), static_cast<unsigned>(status), 0);
    }
}

void StrictWorld::chunks() {
    root(Phase::chunks, 0);
    auto& lv = active();
    if (!tickets.expire(header.time, dimension()).empty()) lv.tickets_changed = true;
    if (dimension() == DimensionId::the_end && gameplay::detail::arena::refresh(*this, tickets))
        lv.tickets_changed = true;
    if (std::exchange(lv.tickets_changed, false)) update_levels(previous.tickets);
    lv.hopper_visits.clear();
    lv.command_writes.clear();
    return_entities();
}

void StrictWorld::return_entities() {
    auto& lv = active();
    const auto first = header.next_entity_id;
    lv.store.return_entities(bundle(), header.time, header.next_entity_id, [&](EntityId prior, const Entity& e) {
        lv.forget_entity(prior);
        auto node = lv.by_id.extract(prior);
        node.key() = e.id;
        lv.by_id.insert(std::move(node));
        if (auto* list = lv.listed(e.kind)) {
            list->erase(prior);
            list->insert(e.id);
        }
        if (e.kind == gameplay::EntityKind::boat) {
            const auto column = chunk_of(block_of(e.position));
            lv.drop_boat(column, prior);
            lv.boats[column].insert(e.id);
        }
        if (e.kind == gameplay::EntityKind::fishing_bobber) lv.lines.at(e.fishing().owner) = e.id;
        // Passengers share a column with the hull. A passenger may
        // receive the new ID either before or after its own boat.
        for (const auto rider : gameplay::detail::travel::riders(e)) lv.riders.at(rider) = e.id;
        if (auto ride = lv.riders.extract(prior); ride) {
            gameplay::detail::travel::rename_rider(*lv.by_id.at(ride.mapped()), prior, e.id);
            ride.key() = e.id;
            lv.riders.insert(std::move(ride));
        }
        if (gameplay::indexed_actor(e) && e.uuid != entity::Uuid{})
            lv.shooters.at(e.uuid) = e.id;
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
    // The store callback is read-only. Order genuine returns once all
    // running IDs have changed, in the store's admission order.
    for (auto n = first; n < header.next_entity_id; ++n) {
        auto& e = *lv.by_id.at(EntityId{n});
        if (e.is_vehicle() && e.vehicle_ride().read().active())
            appearances.at({dimension(), e.id}).vehicle_ride() = e.vehicle_ride();
        if (e.jockey().value) appearances.at({dimension(), e.id}).mob().edit_equipped().jockey = e.jockey();
        if (!e.aboard.read().seats.empty()) appearances.at({dimension(), e.id}).aboard = e.aboard;
        if (!e.undead_family() || !e.undead().can_pick_up_loot) continue;
        gameplay::detail::order_mob(lv.players, lv.section_occupants(), e, e.position, true);
        appearances.at({dimension(), e.id}).undead().set_arrival(e.undead().arrival());
    }
}

void StrictWorld::random_ticks() {
    if (game_rule("randomTickSpeed") <= 0 && !gameplay::thunderstorm(*this)) return;
    auto& lv = active();
    // Selection depends on simulation levels and presences, never on
    // section contents. Even a stone column consumes precipitation draws.
    if (lv.random_order.stale()) {
        std::vector<ChunkPos> selected;
        for (const auto& [pos, levels] : lv.loaded)
            if (gameplay::random_ticks_run(bundle().rules->random_ticks, levels.simulation, pos, lv.players))
                selected.push_back(pos);
        (void)lv.random_order.of(std::move(selected), bundle().rules->id == contracts::portal_rules);
    }
    std::uint64_t index = 0;
    for (const auto pos : lv.random_order.chunks()) {
#ifdef CIRCUIT_BENCH_RESOURCES
        if (auto* r = bench::Resources::active) r->request({dimension(), pos}, r->random_columns);
#endif
        root(Phase::random_ticks, index++);
        start_unit(unit::RandomTicks{pos});
        const auto speed = gameplay::detail::begin_random_ticks(*this, pos);
        if (!speed) continue;
        // Re-read after each turn. Growth may have reached the section above.
        for (auto section = lv.store.next_random_section(pos, 0); section < world().sections();
             section = lv.store.next_random_section(pos, section + 1))
            gameplay::detail::tick_random_section(*this, pos, section, speed);
    }
    end_units();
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
        start_unit(unit::BlockEvent{event});
        gameplay::run_block_event(*this, event);
    }
    end_units();
    lv.events.swap(waiting);
}

bool StrictWorld::hold_gateway(ChunkPos pos) {
    const auto before = tickets.list();
    if (!gameplay::detail::request_gateway_column(tickets, header.time, bundle().limits, pos, dimension())) return false;
    active().last_active = header.time;
    update_levels(before, true);
    return_entities();
    return chunk_generation(pos).has_value();
}

bool StrictWorld::hold_drops(ChunkPos pos) {
    if (chunk_generation(pos)) return true;
    if (!gameplay::detail::boats::hold_column(tickets, pos, dimension(), header.time, bundle().limits)) return false;
    // Only this column: the other ticket changes of the tick wait for its
    // chunk stage, which also raises this one where they reach it.
    auto& lv = active();
    lv.last_active = header.time;
    lv.tickets_changed = true;
    set_column_levels(pos, {33, 33}, false);
    return true;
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
        if (!lv.runs(pos, header.time, true) || lv.raised.contains(pos)) continue;
        for (const auto& e : lv.store.payload(pos)->entities)
            if (!e->returns) order.push_back(e->id);
    }
    std::ranges::sort(order);
    gameplay::detail::effect_commands::each_tick(*this, order);
    if (!enchanting.empty()) {
        root(Phase::entities, UINT64_MAX);
        command_program().run_effects(enchanting);
    }
    bool return_ready = false;
    const bool carried = bundle().rules->id == contracts::portal_rules;
    for (std::size_t slot = 0; slot < order.size(); ++slot) {
        // A rider has no turn of its own while it sits.
        if (carried && lv.riders.contains(order[slot])) continue;
        take_turn(order, slot, return_ready);
    }
    end_units();
}

void StrictWorld::take_turn(const std::vector<EntityId>& order, std::size_t slot, bool& return_ready) {
    auto& lv = active();
    const auto id = order[slot];
    root(Phase::entities, id.value);
    const auto* e = lv.find(id);
    if (e) start_unit(unit::Entity{id, e->uuid, e->kind, e->position});
    if (e && (gameplay::detail::transferring_item(*this, *e) || gameplay::detail::travel::departs(*this, id, false)))
        return change_level(id, return_ready);
    gameplay::detail::run_entity_turn(*this, id, {slot, header.started});
    if (!enchanting.empty()) command_program().run_effects(enchanting);
    if (gameplay::detail::travel::departs(*this, id, true)) return change_level(id, return_ready);
    if (bundle().rules->id != contracts::portal_rules || !(e = lv.find(id))) return;
    // Those it carries now follow at once. One that sat down after its own
    // turn of this tick gets a second one.
    for (const auto rider : gameplay::detail::travel::riders(*e)) {
        const auto at = std::ranges::lower_bound(order, rider);
        if (at == order.end() || *at != rider || vehicle_of(rider) != id) continue;
        if (auto* body = entity(rider); body && body->last_tick == header.time) --body->last_tick;
        take_turn(order, static_cast<std::size_t>(at - order.begin()), return_ready);
    }
}

StrictWorld::Party StrictWorld::take_party(EntityId id, Renamed* renamed) {
    auto& lv = active();
    std::vector<EntityId> members{id};
    if (lv.find(id)->kind != gameplay::EntityKind::item)
        for (std::size_t i = 0; i < members.size(); ++i)
            if (const auto* body = lv.find(members[i]))
                std::ranges::copy(gameplay::detail::travel::riders(*body), std::back_inserter(members));
    for (const auto member : members)
        for (const auto key : gameplay::detail::travel::seated_players(*lv.find(member))) {
            gameplay::detail::travel::rise(*this, key);
            if (lv.players.erase(key)) lv.random_order.reset();
        }
    Party party;
    for (const auto member : members) {
        const auto* e = lv.find(member);
        if (!e) throw std::logic_error("strict: missing traveller");
        const auto cell = block_of(e->position);
        const auto from = chunk_of(cell);
        auto& column = lv.store.entities(from);
        const auto it = std::ranges::find(column, e, [](const auto& entry) { return entry.get(); });
        if (it == column.end()) throw std::logic_error("strict: missing traveller");
        record(TraceKind::entity_removed, cell, member.value,
               static_cast<std::uint64_t>(gameplay::RemovalReason::changed_dimension), 0);
        party.push_back(std::move(*it));
        column.erase(it);
        lv.forget_entity(member);
        lv.by_id.erase(member);
        lv.index_body(*party.back(), false);
        lv.riders.erase(member);
        if (auto* list = lv.listed(party.back()->kind)) list->erase(member);
        lv.drop_boat(from, member);
        lv.pearls.erase(member);
        if (gameplay::indexed_actor(*party.back())) lv.shooters.erase(party.back()->uuid);
        lv.update_activity(from);
    }
    if (bundle().rules->id == contracts::portal_rules) {
        // The ids are given to the riders first, then to what they ride.
        const auto rename = [&](auto& self, Entity& body) -> void {
            for (const auto rider : gameplay::detail::travel::riders(body)) {
                auto& seated = **std::ranges::find(party, rider, [](const auto& m) { return m->id; });
                self(self, seated);
                gameplay::detail::travel::rename_rider(body, rider, seated.id);
            }
            if (header.next_entity_id == UINT64_MAX) throw std::overflow_error("strict: entity ids exhausted");
            gameplay::detail::travel::renew(body, {header.next_entity_id++}, bundle());
        };
        rename(rename, *party.front());
    }
    if (renamed)
        for (std::size_t i = 0; i < party.size(); ++i) renamed->emplace_back(members[i], party[i]->id);
    return party;
}

void StrictWorld::publish_party(Party party, float turned, std::vector<Presence>* later) {
    auto& lv = active();
    // What each of them rides, in the order of the party.
    std::map<EntityId, EntityId> carriers;
    std::vector<EntityId> members;
    for (const auto& member : party) {
        members.push_back(member->id);
        for (const auto rider : gameplay::detail::travel::riders(*member)) carriers.emplace(rider, member->id);
    }
    for (auto& member : party) {
        auto& e = *member;
        const auto carrier = carriers.find(e.id);
        const bool rider = carrier != carriers.end();
        if (rider) gameplay::detail::travel::ride_along(*lv.find(carrier->second), e, turned);
        if (e.kind != gameplay::EntityKind::item) {
            gameplay::detail::travel::enter_level(e, dimension());
            gameplay::detail::order_mob(lv.players, lv.section_occupants(), e, e.position, true);
        }
        const auto id = e.id;
        publish_traveller(std::move(member));
        if (rider) bind_vehicle(id, carrier->second);
    }
    for (const auto member : members) {
        const auto& hull = *lv.find(member);
        for (const auto key : gameplay::detail::travel::seated_players(hull)) {
            const auto p = gameplay::detail::travel::settle(*this, hull, key, turned);
            if (later) {
                later->push_back(p);
                continue;
            }
            if (!gameplay::detail::add_presence(lv.players, lv.section_occupants(), p))
                throw std::logic_error("strict: duplicate seated player");
            lv.random_order.reset();
        }
    }
}

gameplay::RuleContext::Renamed StrictWorld::transfer_entity(EntityId id, DimensionId to, contracts::Vec3 at) {
    const auto source = dimension();
    gameplay::detail::leads::depart(*this, id);
    Renamed renamed;
    auto party = take_party(id, &renamed);
    party.front()->position = at;
    enter(to);
    active().last_active = header.time;
    publish_party(std::move(party), 0);
    enter(source);
    return renamed;
}

void StrictWorld::change_level(EntityId id, bool& return_ready) {
    const auto source = dimension();
    const auto& body = *active().find(id);
    const bool item = body.kind == gameplay::EntityKind::item;
    const bool gate = item ? body.item().portal.nether_entry.has_value()
                           : gameplay::detail::travel::route(*this, body) == gameplay::detail::travel::Route::nether;
    const bool to_end = !gate && source == DimensionId::overworld;
    if (to_end && end_arrivals.empty()) {
        gameplay::detail::request_end_platform(tickets, header.time, bundle().limits);
        level(DimensionId::the_end).tickets_changed = true;
    }
    if (!item) gameplay::detail::leads::depart(*this, id);
    auto party = take_party(id);
    if (to_end) {
        end_arrivals.push_back(std::move(party));
        return;
    }
    if (gate) {
        auto trip = gameplay::detail::plan_trip(*this, *party.front());
        if (source == DimensionId::overworld) {
            constexpr auto dest = DimensionId::the_nether;
            level(dest).store.find_portal(trip.search);
            gameplay::detail::request_gate_column(tickets, header.time, bundle().limits, dest, trip.search);
            level(dest).tickets_changed = true;
            nether_arrivals.emplace_back(std::move(party), std::move(trip));
            return;
        }
        constexpr auto dest = DimensionId::overworld;
        enter(dest);
        active().store.find_portal(trip.search);
        const auto old = tickets.list();
        gameplay::detail::request_gate_column(tickets, header.time, bundle().limits, dest, trip.search);
        update_levels(old, true);
        return_entities();
        active().last_active = header.time;
        const auto turned = gameplay::detail::finish_trip(*this, *party.front(), trip);
        publish_party(std::move(party), turned);
        enter(source);
        return;
    }
    // The overworld has already completed its own entity phase. Only
    // activate the landing and publish the traveller.
    enter(DimensionId::overworld);
    const auto site = gameplay::detail::arrival_site(gameplay::detail::spawn_in_border(*this, shared_spawn()));
    if (!return_ready) {
        const auto old = tickets.list();
        gameplay::detail::request_return_column(tickets, header.time, bundle().limits, site);
        update_levels(old, true);
        return_entities();
        active().last_active = header.time;
        return_ready = true;
    }
    const auto turned = gameplay::detail::return_arrival(*this, *party.front(), site, shared_yaw());
    publish_party(std::move(party), turned);
    enter(source);
}

void StrictWorld::publish_traveller(std::unique_ptr<Entity> item) {
    auto& lv = active();
    auto& e = *item;
    const auto target = chunk_of(block_of(e.position));
    if (!lv.store.generation(target)) throw std::logic_error("strict: missing portal landing");
    if (!lv.by_id.emplace(e.id, &e).second) throw std::logic_error("strict: duplicate traveller");
    if (const auto* taken = lv.enlist(e)) throw std::logic_error(std::string("strict: ") + taken);
    lv.index_body(e, true);
    lv.store.entities(target).push_back(std::move(item));
    lv.update_activity(target);
    appearances.emplace(std::pair{dimension(), e.id}, e);
    gameplay::detail::record_arrival(*this, e);
}

void StrictWorld::accept_nether_arrivals(std::vector<Presence>& later) {
    root(Phase::chunks, 1);
    active().last_active = header.time;
    for (auto& [party, trip] : nether_arrivals) {
        // An earlier traveller may just have built a suitable exit.
        if (!trip.search.nearest()) active().store.find_portal(trip.search);
        const auto turned = gameplay::detail::finish_trip(*this, *party.front(), trip);
        publish_party(std::move(party), turned, &later);
    }
    nether_arrivals.clear();
}

void StrictWorld::accept_end_arrivals(std::vector<Presence>& later) {
    root(Phase::chunks, 1);
    active().last_active = header.time;
    gameplay::detail::place_end_platform(*this);
    for (auto& party : end_arrivals) {
        const auto turned = gameplay::detail::end_arrival(*party.front());
        publish_party(std::move(party), turned, &later);
    }
    end_arrivals.clear();
}

void StrictWorld::tick_block_entities() {
    auto& lv = active();
    auto& order = lv.block_entity_order;
    if (lv.block_order_stale) {
        order.clear();
        lv.block_order_stale = false;
        for (auto c : lv.block_entity_columns) {
            // A reloaded column resumes without another level change.
            if (!lv.runs(c, header.time)) {
                lv.block_order_stale = true;
                continue;
            }
            for (const auto& [pos, be] : lv.store.payload(c)->block_entities)
                order.emplace_back(be->order, pos);
        }
        std::ranges::sort(order);
    }
    // Those beyond the world border rest, each by its own position (both
    // official servers), while blocks and entities around them go on.
    const auto inside = border();
    for (const auto& [index, pos] : order) {
        if (!inside.contains(pos)) continue;
        root(Phase::block_entities, index);
        start_unit(unit::BlockEntity{pos});
        gameplay::run_block_entity(*this, pos);
    }
    end_units();
}

void StrictWorld::begin_tick(const ChangeFeed& changes) {
    replaced().reset();
    if (header.time == UINT64_MAX) throw std::overflow_error("strict: time exhausted");
    ++header.time;
    std::swap(previous, current);
    section_turns = 0;
    if (!changes.blocks.empty() || !changes.chunks.empty()) {
        for (auto id : contracts::level_order)
            if (auto& cache = lights[static_cast<std::size_t>(id)])
                cache->refresh(id, changes, level(id).store);
    }
    for (auto id : contracts::level_order) {
        auto& lv = level(id);
        lv.raised.clear();
        lv.coverage_changed = false;
        lv.store.begin_tick();
        lv.store.resume(header.time);
    }
    if (identities) identities->begin(published.gone, published.found);
    appearances.clear();
    protections.clear();
    cart_paths.clear();
    criteria.clear();
    fitted.clear();
    granted.clear();
    records.clear();
    score_updates.clear();
    block_effects = {};
    score_releases.clear();
    boss_updates.clear();
    storage_updates.clear();
    placement_budget = {};
    function_budget = {};
    placement_updates.clear();
    gameplay::score_events::begin(*this);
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
    const auto release_offset = pending ? score_releases.size() : 0;
    const auto boss_offset = pending ? boss_updates.size() : 0;
    const auto storage_offset = pending ? storage_updates.size() : 0;
    const auto placement_offset = pending ? placement_updates.size() : 0;
    const auto offset = pending ? records.size() : 0;
    commands(inputs, changes);
    auto result = capture_command_prefix(header.time, first, std::span(records).subspan(offset), inventories,
                                         appearances, inputs, protections,
                                         [&](DimensionId d, BlockPos p) { return level(d).find(p); },
                                         [&](DimensionId d, EntityId id) { return level(d).find(id); });
    result.scores.assign(score_updates.begin() + score_offset, score_updates.end());
    result.score_releases.assign(score_releases.begin() + release_offset, score_releases.end());
    result.bossbars.assign(boss_updates.begin() + boss_offset, boss_updates.end());
    result.command_storage.assign(storage_updates.begin() + storage_offset, storage_updates.end());
    result.placements.assign(placement_updates.begin() + placement_offset, placement_updates.end());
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
    // They see the new game time but the day time before its step.
    const auto functions = scheduled_functions();
    if (game_rule("doDaylightCycle")) {
        if (header.day_time == INT64_MAX) throw std::overflow_error("strict: day time exhausted");
        ++header.day_time;
    }
    // Wait for the last command before allocating IDs. A join followed
    // by another disconnect keeps the flights in the player record.
    std::vector<std::pair<DimensionId, Entity>> returning;
    const auto bring_back = [&](DimensionId host, std::vector<Entity> group) {
        const auto column = chunk_of(block_of(group.front().position));
        if (!gameplay::detail::boats::hold_root(tickets, column, host, header.time, bundle().limits))
            throw std::overflow_error("strict: no ticket for returning boat");
        level(host).tickets_changed = true;
        for (auto& e : gameplay::detail::boats::resume_root(std::move(group), header.next_entity_id, bundle()))
            returning.emplace_back(host, std::move(e));
    };
    for (auto& stray : pending->strays) bring_back(stray.host, std::move(stray.group));
    for (const auto& [owner, host] : pending->pearl_returns) {
        auto& account = player(owner);
        if (!account.saved_boat.empty()) bring_back(host, std::exchange(account.saved_boat, {}));
        auto& saved = account.pearls;
        for (const auto& p : saved) {
            if (header.next_entity_id == UINT64_MAX ||
                !gameplay::detail::hold_returning_pearl(tickets, p, header.time, bundle().limits))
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
        scheduled(TickList::block, id == DimensionId::overworld ? functions : 0);
        scheduled(TickList::fluid);
        chunks();
        for (auto& [host, e] : returning) {
            if (host != id) continue;
            active().last_active = header.time;
            gameplay::detail::boats::seat_returned(*this, e);
            for (const auto rider : gameplay::detail::travel::riders(e)) bind_vehicle(rider, e.id);
            if (!e.is_vehicle() && e.kind != gameplay::EntityKind::ender_pearl) {
                auto& host_level = active();
                gameplay::detail::order_mob(host_level.players, host_level.section_occupants(), e, e.position, true);
            }
            publish_traveller(std::make_unique<Entity>(std::move(e)));
        }
        std::vector<Presence> incoming;
        if (id == DimensionId::the_nether && !nether_arrivals.empty()) accept_nether_arrivals(incoming);
        if (id == DimensionId::the_end && !end_arrivals.empty()) accept_end_arrivals(incoming);
        auto& lv = active();
        bool walked = false;
        for (auto& trip : arrivals) {
            if (trip.destination != id) continue;
            if (!std::exchange(walked, true)) root(Phase::chunks, 2);
            if (trip.gate && !trip.gate->search.nearest()) lv.store.find_portal(trip.gate->search);
            incoming.push_back(gameplay::detail::land_player(*this, trip, shared_yaw()));
            lv.last_active = header.time;
        }
        // Some hooks have no entity turn at all. Use the per-owner
        // index, including suspended columns. Only retire the line
        // present at logout, even on a same-batch reconnect and cast.
        const auto retire_lines = [&] {
            if (lv.lines.empty()) return;
            std::vector<EntityId> stale;
            for (const auto& [owner, hook] : lv.lines) {
                const auto& e = *lv.by_id.at(hook);
                const auto pos = chunk_of(block_of(e.position));
                const auto* inventory = peek_player(owner);
                if (pending->cut_lines.contains(e.uuid) || !lv.store.generation(pos) ||
                    (!lv.runs(pos, header.time, true) &&
                     (!lv.players.contains(owner) || !inventory || !gameplay::detail::line_held(*inventory, e.position))))
                    stale.push_back(hook);
            }
            if (stale.empty()) return;
            std::ranges::sort(stale);
            root(Phase::chunks, 6);
            for (auto hook : stale) gameplay::detail::discard_line(*this, hook, lv.by_id.at(hook)->position);
        };
        if (lv.loaded.empty()) {
            retire_lines();
            continue;
        }
        const bool busy = !lv.players.empty() || tickets.keeps_active(id);
        if (busy) lv.last_active = header.time;
        if (id == DimensionId::the_end && header.end_fight && gameplay::detail::arena::running(tickets, header.time)) {
            root(Phase::chunks, 7);
            gameplay::detail::arena::advance(*this);
        }
        if (native_plains_habitat && id == DimensionId::overworld && header.time % 400 == 0 &&
            !lv.players.empty() && game_rule("doMobSpawning")) {
            std::vector<ChunkPos> habitat;
            const NearbyPlayers nearby(lv.players);
            for (const auto& [pos, levels] : lv.loaded)
                if (lv.runs(pos, header.time, true) && nearby(pos))
                    habitat.push_back(pos);
            root(Phase::chunks, 3);
            gameplay::animal::natural_groups(*this, shared_spawn(), std::move(habitat));
        }
        if (id == DimensionId::overworld && (native_plains_habitat || header.spawn_monsters) &&
            bundle().rules->id == contracts::portal_rules && !lv.players.empty() &&
            game_rule("doMobSpawning") && game_rule("doTraderSpawning") &&
            gameplay::spawning::trader_due(header.traders)) {
            std::vector<ChunkPos> ticking;
            const NearbyPlayers nearby(lv.players);
            for (const auto& [pos, levels] : lv.loaded)
                if (lv.runs(pos, header.time, true) && nearby(pos)) ticking.push_back(pos);
            root(Phase::chunks, 8);
            gameplay::spawning::trade_caravan(*this,header.traders,ticking,seed);
        }
        const auto* monster_terrain = header.spawn_monsters && id != DimensionId::overworld && spatial
            ? spatial->select(id) : nullptr;
        const bool monster_level = id == DimensionId::overworld || (monster_terrain && monster_terrain->has_population());
        if (header.spawn_monsters && id == DimensionId::overworld)
            gameplay::spawning::decide_siege(*this, header.siege, seed);
        const bool monsters = header.spawn_monsters && monster_level && header.difficulty;
        const bool fish = header.spawn_water_ambient && id == DimensionId::overworld;
        if ((monsters || fish) && !lv.players.empty() && game_rule("doMobSpawning")) {
            // Spawning creatures leaves tickets and player positions in place.
            // Both passes use the same columns, with an extra light check for monsters.
            std::vector<ChunkPos> monster_columns, fish_columns;
            const auto* light = monsters ? &light_source(id) : nullptr;
            const auto previous_light = [&](ChunkPos c) { return light->loaded(c); };
            const auto loaded = [&](ChunkPos c) { return lv.loaded.contains(c); };
            const NearbyPlayers nearby(lv.players);
            for (const auto& [pos, levels] : lv.loaded) {
                if (!lv.runs(pos, header.time, true) || !nearby(pos)) continue;
                if (fish) fish_columns.push_back(pos);
                if (light && (!lv.coverage_changed || gameplay::spawning::has_spawn_light(pos, previous_light, loaded)))
                    monster_columns.push_back(pos);
            }
            const auto sea = spatial ? spatial->sea_level() : world().min_y + 1;
            if (monsters) {
                root(Phase::chunks, 4);
                gameplay::spawning::spawn_monsters(*this, shared_spawn(), sea, header.weather, std::move(monster_columns),
                                                   seed, &header.patrol_delay, &header.insomnia_delay, &header.siege);
            }
            if (fish) {
                root(Phase::chunks, 5);
                const auto layers = lv.store.common_layers(fish_columns);
                gameplay::spawning::spawn_fish(*this, shared_spawn(), sea, std::move(fish_columns), layers);
            }
        }
        if (bundle().rules->id == contracts::portal_rules &&
            (!lv.players.empty() || !header.raids.empty()) &&
            gameplay::level_awake(busy, header.time, lv.last_active, header.started)) {
            root(Phase::chunks, 6);
            gameplay::detail::raids::tick(*this, &lv.players);
        }
        retire_lines();
        if (bundle().rules->id == contracts::portal_rules && !lv.players.empty()) {
            // Both versions use the load ticket, even outside simulation
            // distance. Only 1.21.8 includes the first outer ring.
            const auto maximum = bundle().protocol == 772 ? 32 : 31;
            const NearbyPlayers nearby(lv.players);
            for (const auto& [pos, levels] : lv.loaded)
                if (levels.load <= maximum && nearby(pos)) lv.store.inhabit(pos);
        }
        random_ticks();
        block_events();
        if (gameplay::level_awake(busy, header.time, lv.last_active, header.started)) {
            if (contracts::has_player_rules(bundle().rules->id) && !lv.players.empty()) {
                root(Phase::entities, 0);
                if (gameplay::tick_avatars(*this, lv.players, pending->poses, header.weather.rain_visible(), skipped))
                    lv.random_order.reset();
                end_units();
                if (bundle().rules->id == contracts::portal_rules) {
                    const auto departed = std::erase_if(lv.players, [&](const auto& entry) {
                        const auto key = entry.first;
                        player_turn(key);
                        auto& avatar = player(key).avatar.value();
                        auto trip = gameplay::detail::player_portal_turn(
                            *this, key, avatar, pending->poses.get(key).pose,
                            gameplay::detail::spawn_in_border(*this, shared_spawn()));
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
                            auto p = gameplay::detail::land_player(*this, *trip, shared_yaw());
                            if (trip->destination == id) incoming.push_back(p);
                            else if (!gameplay::detail::add_presence(arrival.players, arrival.section_occupants(), p))
                                throw std::logic_error("strict: duplicate returning player");
                            enter(id);
                        }
                        return true;
                    });
                    end_units();
                    if (departed) lv.random_order.reset();
                }
            }
            for (const auto& p : incoming) {
                if (!gameplay::detail::add_presence(lv.players, lv.section_occupants(), p)) throw std::logic_error("strict: duplicate arrival");
                lv.random_order.reset();
            }
            tick_entities();
            tick_block_entities();
        }
    }
    end_units();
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
    gameplay::score_events::finish(*this);
    // Prefixes publish ordered outcomes. Materialize the immutable board
    // only once when the tick closes, even after many prefixes.
    bool wrote_score{}, wrote_storage{};
    for (const auto& placement : placement_updates) {
        const auto& result = placement.result;
        if (!result.assigned()) continue;
        wrote_score |= std::ranges::any_of(placement.command.stores, [](const auto& entry) {
            return std::holds_alternative<std::vector<contracts::ScoreKey>>(entry.target);
        });
        wrote_storage |= std::ranges::any_of(result.storage, [](const auto& value) { return value.has_value(); });
    }
    if (!score_updates.empty() || !score_releases.empty() || wrote_score)
        header.scores = gameplay::ScoreSnapshot(scoreboard.image());
    if (std::ranges::any_of(boss_updates, [](const auto& write) { return write.result.has_value(); }))
        header.bossbars = gameplay::BossSnapshot(bossbars.image());
    if (wrote_storage || std::ranges::any_of(storage_updates, [](const auto& write) { return write.result.has_value(); }))
        header.command_storage = gameplay::StorageSnapshot(command_store.image());
    header.templates = structure_library; // shares the entries
    publish();
    pending.reset();
    failed = false;
}

} // namespace circuit::runtime::detail
