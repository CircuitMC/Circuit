// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/game_data.hpp>
#include "block_program_state.hpp"
#include "../gameplay/placement_cell.hpp"
#include "../gameplay/command_tick.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <stdexcept>

namespace circuit::runtime::detail {
using namespace contracts;
gameplay::command_cell::Reply BlockProgramState::run(BlockPos pos, const CommandMemory& memory, EntityId vehicle) {
    if (!interpreter) throw std::logic_error("enabled command block requires the command interpreter");
    BlockSource source{ctx, pos, rules, board, bars, tickets, store, day, effects, work, [this](const Command& cmd) { return apply(cmd); }, vehicle};
    return interpreter(source, memory);
}

void BlockProgramState::run_function(BlockPos spawn, const gameplay::FunctionSchedule::Entry& entry, bool early) {
    if (!interpreter) throw std::logic_error("a scheduled function requires the command interpreter");
    CommandMemory memory;
    memory.command = std::string("function ") + (entry.tag ? "#" : "") + entry.id;
    memory.track = false;
    BlockSource source{ctx, spawn, rules, board, bars, tickets, store, day, effects, work, [this](const Command& cmd) { return apply(cmd); }, {}, true, {}, early};
    this->early = early;
    (void)interpreter(source, memory);
}

std::vector<gameplay::FunctionSchedule::Entry> BlockProgramState::early_functions(
    gameplay::FunctionSchedule& schedule, const BlockInterpreter& interpreter, std::int64_t now) {
    std::vector<gameplay::FunctionSchedule::Entry> calls;
    const auto call = [&](const std::vector<std::string>& names) {
        for (const auto& name : names) calls.push_back({now - 1, false, name});
    };
    // A start and a reload make the tag due at once. /schedule cannot.
    const auto& waiting = schedule.entries();
    if (!waiting.empty() && waiting.front().due < now && waiting.front().names("minecraft:load", true)) {
        (void)schedule.take_due(now);
        call(interpreter.on_load);
    }
    call(interpreter.on_tick);
    return calls;
}

void BlockProgramState::run_command(const RunCommand& command) {
    if (!interpreter) throw std::logic_error("a running command requires the command interpreter");
    const auto* user = ctx.peek_player(command.player);
    if (!user || !user->avatar) return;
    const auto at = user->avatar->position;
    const gameplay::CommandActorLevel scope(ctx, user->avatar->dimension);
    CommandMemory memory;
    memory.command = command.text;
    memory.track = false;
    BlockSource source{ctx, block_of(at), rules, board, bars, tickets, store, day, effects, work, [this](const Command& cmd) { return apply(cmd); },
                       {}, false, command.player};
    (void)interpreter(source, memory);
}

void BlockProgramState::run_effects(std::vector<gameplay::RuleContext::EffectCommand>& waiting) {
    // A command can hurt somebody and so cause further effects.
    for (int round = 0; round < 8 && !waiting.empty() && !work.empty(); ++round)
        for (const auto& effect : std::exchange(waiting, {})) {
            const gameplay::CommandActorLevel scope(ctx, effect.dimension);
            CommandMemory memory;
            memory.command = effect.text;
            memory.track = false;
            BlockSource source{ctx, effect.at, rules, board, bars, tickets, store, day, effects, work, [this](const Command& cmd) { return apply(cmd); }, {}, true};
            (void)interpreter(source, memory);
        }
    waiting.clear();
}

BlockSource::Result BlockProgramState::apply(const Command& command) {
    const auto& body = command.body;
    if (!supports_extension(command, portal_rules, ctx.bundle().id)) return {};
    // Journal admissions fit in a signed long. Scheduled roots follow
    // them and share the same relative order across the HUD streams.
    const std::uint64_t sequence = (std::uint64_t{1} << 63) + scores.size() + storage.size() + placements.size() + boss_updates.size();
    if (const auto* add = contracts::get_if<AddTicket>(&body)) {
        if (!tickets.add(*add, command.dimension, ctx.now(), ctx.bundle().limits)) return {};
        tickets_changed(command.dimension);
        return {true, 1};
    }
    if (const auto* remove = contracts::get_if<RemoveTicket>(&body)) {
        if (!tickets.remove(remove->ticket)) return {};
        tickets_changed(command.dimension);
        return {true, 1};
    }
    if (const auto* bar = contracts::get_if<BossMutation>(&body)) {
        const auto& entry = boss_updates.emplace_back(sequence, *bar, bars.apply(*bar));
        return {bool(entry.result), 0};
    }
    if (const auto* score = contracts::get_if<ScoreMutation>(&body)) {
        auto& entry = scores.emplace_back(sequence, *score, board.apply(*score));
        if (entry.result) entry.profiles = gameplay::score_events::labels(ctx, board, *score);
        if (const auto* op = std::get_if<ScoreMutation::Operate>(&score->write)) {
            const auto value = board.get({op->source.holder(), op->source.objective()});
            if (value) entry.source = *value;
        }
        return {bool(entry.result), entry.result.value_or(0)};
    }
    if (const auto* value = contracts::get_if<CommandStorage>(&body)) {
        const auto& entry = storage.emplace_back(sequence, *value, store.apply(*value));
        return {bool(entry.result), entry.result ? 1 : 0};
    }
    if (const auto* rule = contracts::get_if<SetGameRule>(&body)) {
        if (!gameplay::check_game_rule(ctx.bundle(), *rule, ctx.data() && ctx.data()->minecart_improvements)) return {};
        gameplay::set_game_rule(ctx.bundle(), rules, *rule);
        effects.rules.push_back(*rule);
        return {true, rule->value};
    }
    if (const auto* clock = contracts::get_if<SetDayTime>(&body)) {
        if (clock->time < 0) return {};
        day = clock->time;
        return {true, static_cast<std::int32_t>(day % 24000)};
    }
    if (const auto* change = contracts::get_if<SetWeather>(&body)) {
        if (static_cast<std::uint8_t>(change->kind) >= weather_kind_count || change->duration < 0) return {};
        gameplay::set_weather(weather, *change, random);
        return {true, change->duration};
    }
    if (const auto* d = contracts::get_if<SetDifficulty>(&body)) {
        if (d->difficulty > max_difficulty || difficulty == d->difficulty) return {};
        if (ctx.host_rules().hardcore) return {true, 0};
        difficulty = d->difficulty;
        effects.difficulty = difficulty;
        return {true, 0};
    }
    if (const auto* change = contracts::get_if<WorldBorderChange>(&body)) {
        if (!change->valid()) return {};
        change->apply(border);
        effects.border = border;
        return {true, 0};
    }
    if (const auto* home = contracts::get_if<SetWorldSpawn>(&body)) {
        world_spawn = *home;
        return {true, 1};
    }
    if (const auto* mode = contracts::get_if<SetDefaultGameMode>(&body)) {
        default_mode = mode->mode;
        return {true, 0};
    }
    if (const auto* spawn = contracts::get_if<SetPlayerSpawn>(&body))
        return gameplay::apply_spawnpoint(ctx, *spawn, command.dimension) ? BlockSource::Result{true, 1} : BlockSource::Result{};
    if (const auto* move = contracts::get_if<PlayerTransport>(&body))
        return ctx.transport_player(*move, command.dimension) ? BlockSource::Result{true, 1} : BlockSource::Result{};
    // `execute in` reaches the other levels as well.
    const gameplay::CommandActorLevel scope(ctx, command.dimension);
    if (const auto* block = contracts::get_if<SetBlock>(&body)) {
        if (!block->command_placement) return {};
        const auto result = gameplay::detail::placement_cell(ctx, *block, false);
        return result && *result ? BlockSource::Result{true, 1} : BlockSource::Result{};
    }
    if (const auto* group = contracts::get_if<StoredPlacement>(&body)) {
        auto result = gameplay::apply_stored_placement(ctx, sequence, *group, board, store, budget, write, early);
        const auto& entry = placements.emplace_back(sequence, *group, std::move(result));
        return {entry.result.value(true) != 0, entry.result.value(false), &entry.result};
    }
    if (const auto* open = contracts::get_if<ResolveLoot>(&body)) {
        const auto* box = ctx.peek_block_entity(open->pos);
        if (!box || !box->loot || box->loot.seed != open->expected_seed || !ctx.block(open->pos).is(box->kind))
            return {};
        gameplay::detail::open_bonus(ctx, open->pos);
        return {true, 1};
    }
    if (const auto* edit = contracts::get_if<ChangeBlockData>(&body)) {
        auto commit = gameplay::command_cell::change(ctx, *edit);
        if (!commit) return {};
        (*commit)();
        return {true, 1};
    }
    const auto* mode = contracts::get_if<PlayerMode>(&body);
    if (mode || contracts::holds_alternative<PlayerEffect>(body) || contracts::holds_alternative<PlayerHurt>(body)) {
        if (mode && effects.modes.size() >= 4096) return {};
        auto result = gameplay::apply_avatar(ctx, body, poses, hands);
        if (!result) return {};
        if (mode) {
            if (result->present) ctx.spectator_status(result->player, result->spectator);
            effects.modes.push_back(*mode);
        } else if (!result->present) ctx.remove_dead_player(result->player);
        return {true, 1};
    }
    if (gameplay::apply_inventory(ctx, body)) return {true, 1};
    if (gameplay::apply_summon(ctx, body)) return {true, 1};
    return {};
}
} // namespace circuit::runtime::detail
